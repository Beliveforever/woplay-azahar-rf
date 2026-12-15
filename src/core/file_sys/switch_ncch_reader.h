// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../../../../GBAStationEX/modules/resources/include/woplay/resources/ctr/ncch_crypto.hpp"
#include "common/file_derived.h"
#include "core/file_sys/seed_db.h"
#include "core/hw/aes/key.h"
#include <cryptopp/aes.h>
#include <cryptopp/modes.h>
#include <cryptopp/sha.h>

namespace FileSys {
namespace crypto = gbastation::resources::ctr::ncch;

// A read-only view of a cartridge partition. ExeFS, RomFS and their copies use the
// same immutable offsets. Every read has its own counter, including unaligned reads.
class SwitchNcchReader final : public FileUtil::IOFileBase {
    crypto::Layout layout;

    static void Transform(const crypto::Block& key, const crypto::Block& iv, u64 offset,
                          u8* bytes, std::size_t count) {
        CryptoPP::CTR_Mode<CryptoPP::AES>::Decryption aes(key.data(), key.size(), iv.data());
        aes.Seek(offset);
        aes.ProcessData(bytes, bytes, count);
    }
    static auto Hash(const crypto::Bytes& data) {
        std::array<u8, 32> result{};
        CryptoPP::SHA256{}.CalculateDigest(result.data(), data.data(), data.size());
        return result;
    }
    static crypto::Block SeedFor(const u8* bytes) {
        u64_le id;
        std::memcpy(&id, bytes, 8);
        auto seed = GetSeed(id);
        if (!seed) throw std::runtime_error("Missing NCCH seed");
        return *seed;
    }

public:
    SwitchNcchReader(std::unique_ptr<IOFileBase> source, crypto::Layout regions)
        : layout(std::move(regions)) {
        Child() = std::move(source);
    }
    static crypto::Layout ReadLayout(const std::unique_ptr<IOFileBase>& file) {
        auto read = [&](u64 pos, std::size_t size) {
            crypto::Bytes bytes(size);
            if (file->ReadAtBytes(bytes.data(), size, pos) != size)
                throw std::runtime_error("Truncated NCCH");
            return bytes;
        };
        crypto::Keys keys;
        auto stream = HW::AES::GetKeysStream();
        crypto::loadKeys(keys, stream);
        return crypto::Layout::parse(read(0, 512), file->GetSize(), keys, read, Transform, Hash,
                                     SeedFor);
    }
    static std::unique_ptr<IOFileBase> OpenEncrypted(std::unique_ptr<IOFileBase>& file) {
        auto regions = ReadLayout(file);
        return std::make_unique<SwitchNcchReader>(std::move(file), std::move(regions));
    }
    std::unique_ptr<IOFileBase> OpenCopy() const override {
        return std::make_unique<SwitchNcchReader>(Child()->OpenCopy(), layout);
    }
private:
    // Rebuild counters from the cartridge on restore, never serialize derived keys.
    SwitchNcchReader() = default;
    friend class boost::serialization::access;
    template <class Archive>
    void serialize(Archive& ar, const unsigned int) {
        ar & boost::serialization::base_object<IOFileBase>(*this);
        if constexpr (Archive::is_loading::value) {
            if (!Child() || !Child()->IsOpen())
                throw std::runtime_error("Missing cartridge on restore");
            layout = ReadLayout(Child());
        }
    }

protected:
    FileUtil::IOType::Type MyType() const override {
        return FileUtil::IOType::Type::CryptoFile;
    }
    std::size_t ReadImpl(void* data, std::size_t length, std::size_t elem_size) override {
        const auto pos = Tell();
        const auto n = IOFileBase::ReadImpl(data, length, elem_size);
        layout.transform(pos, static_cast<u8*>(data), n * elem_size, Transform);
        return n;
    }
    std::size_t ReadAtImpl(void* data, std::size_t length, std::size_t pos) override {
        const auto n = IOFileBase::ReadAtImpl(data, length, pos);
        layout.transform(pos, static_cast<u8*>(data), n, Transform);
        return n;
    }
    std::size_t WriteImpl(const void*, std::size_t, std::size_t) override { return 0; }
};
} // namespace FileSys

BOOST_CLASS_EXPORT_KEY(FileSys::SwitchNcchReader)
