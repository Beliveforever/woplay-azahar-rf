// SPDX-License-Identifier: GPL-3.0-or-later
#include "common/switch_state_stream.h"
#include <memory>
#include <stdexcept>
#include <zstd.h>

namespace Common::Compression {
namespace {
// Avoid holding a second copy of the entire 3DS RAM image during compression.
constexpr std::size_t MaxDecoded = 1024u * 1024 * 1024;
class StateWriter final : public std::streambuf {
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> ctx{ZSTD_createCCtx(), ZSTD_freeCCtx};
    std::vector<char> input = std::vector<char>(128 * 1024);
    std::vector<std::uint8_t> chunk = std::vector<std::uint8_t>(ZSTD_CStreamOutSize());
    std::vector<std::uint8_t>& bytes;
    std::size_t total = 0;

    void Write(ZSTD_EndDirective mode) {
        ZSTD_inBuffer in{pbase(), static_cast<std::size_t>(pptr() - pbase()), 0};
        if (in.size > MaxDecoded - total) throw std::length_error("State data too large");
        total += in.size;
        for (;;) {
            ZSTD_outBuffer out{chunk.data(), chunk.size(), 0};
            const auto left = ZSTD_compressStream2(ctx.get(), &out, &in, mode);
            if (ZSTD_isError(left)) throw std::runtime_error(ZSTD_getErrorName(left));
            if (bytes.size() + out.pos > MaxSwitchStateBytes)
                throw std::length_error("Compressed state exceeds 256 MiB");
            bytes.insert(bytes.end(), chunk.data(), chunk.data() + out.pos);
            if (in.pos == in.size && (mode == ZSTD_e_continue || !left)) break;
        }
        setp(input.data(), input.data() + input.size());
    }

    int_type overflow(int_type c) override {
        Write(ZSTD_e_continue);
        return traits_type::eq_int_type(c, traits_type::eof()) ? traits_type::not_eof(c)
                                                               : sputc(traits_type::to_char_type(c));
    }
public:
    explicit StateWriter(std::vector<std::uint8_t>& dst) : bytes(dst) {
        if (!ctx || ZSTD_isError(ZSTD_CCtx_setParameter(ctx.get(), ZSTD_c_checksumFlag, 1)))
            throw std::runtime_error("Could not initialize state compression");
        setp(input.data(), input.data() + input.size());
    }
    void Finish() { Write(ZSTD_e_end); }
};
} // namespace

void AppendSwitchState(std::vector<std::uint8_t>& output,
                       const std::function<void(std::ostream&)>& serialize) {
    StateWriter writer(output);
    std::ostream stream(&writer);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    serialize(stream);
    writer.Finish();
}

bool CheckSwitchState(std::span<const std::uint8_t> bytes) {
    // Validate the entire frame before Boost can tear down the running machine.
    if (bytes.empty() || bytes.size() > MaxSwitchStateBytes) return false;
    std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (!ctx || ZSTD_isError(ZSTD_DCtx_setParameter(ctx.get(), ZSTD_d_windowLogMax, 27))) return false;
    ZSTD_inBuffer in{bytes.data(), bytes.size(), 0};
    std::vector<char> scratch(ZSTD_DStreamOutSize());
    std::size_t total = 0;
    for (;;) {
        const auto before = in.pos;
        ZSTD_outBuffer out{scratch.data(), scratch.size(), 0};
        const auto left = ZSTD_decompressStream(ctx.get(), &out, &in);
        if (ZSTD_isError(left) || out.pos > MaxDecoded - total) return false;
        total += out.pos;
        if (!left) return in.pos == in.size && total > 0;
        if (in.pos == before && !out.pos) return false;
    }
}
} // namespace Common::Compression
