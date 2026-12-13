// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <switch.h>

#include "citra_switch/horizon_heap.h"
#ifdef AZAHAR_WOPLAY_MODULE
#include <cstdio>
#include "native_game.h"
extern "C" void* __real_envGetHeapOverrideAddr();
extern "C" u64 __real_envGetHeapOverrideSize();
#endif

extern "C" {
extern char* fake_heap_start;
extern char* fake_heap_end;
}

namespace {
std::size_t s_unusable_bytes;
}

// Let's try not to immediately die if there was memory leaked prior
// (Or let's not leak memory but we can't guarantee that for some reason)
extern "C" void __libnx_initheap() {
    u64 base = 0;
    u64 size = 0;
    if (envHasHeapOverride()) {
        base = reinterpret_cast<u64>(envGetHeapOverrideAddr());
        size = envGetHeapOverrideSize();
    } else {
        u64 total = 0;
        u64 used = 0;
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        size = (total - used - 0x200000) & ~u64{0x1FFFFF};
        void* heap = nullptr;
        if (R_FAILED(svcSetHeapSize(&heap, size))) {
            diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
        }
        base = reinterpret_cast<u64>(heap);
    }

    const u64 end = base + size;
    u64 best_start = base;
    u64 best_size = 0;
    u64 span_start = base;
    for (u64 addr = base; addr < end;) {
        MemoryInfo info{};
        u32 page_info = 0;
        if (R_FAILED(svcQueryMemory(&info, &page_info, addr))) {
            best_start = base;
            best_size = size;
            break;
        }
        const u64 next = info.addr + info.size < end ? info.addr + info.size : end;
        if (info.perm != Perm_Rw || info.attr != 0) {
            span_start = next;
        } else if (next - span_start > best_size) {
            best_start = span_start;
            best_size = next - span_start;
        }
        addr = next;
    }

    s_unusable_bytes = size - best_size;
    fake_heap_start = reinterpret_cast<char*>(best_start);
    fake_heap_end = reinterpret_cast<char*>(best_start + best_size);
}

namespace SwitchFrontend {
std::size_t GetUnusableHeapBytes() {
    return s_unusable_bytes;
}

#ifdef AZAHAR_WOPLAY_MODULE
void LogReturnHeap(const char* stage) {
    if (!woplay_core_log_enabled(2) || !envHasHeapOverride()) {
        return;
    }
    // HBL can reuse the entire initial heap, including the regions excluded
    // from the narrower allocator range returned by switch_child_heap.c.
    const u64 start = reinterpret_cast<u64>(__real_envGetHeapOverrideAddr());
    const u64 size = __real_envGetHeapOverrideSize();
    u64 base{};
    if (R_FAILED(svcGetInfo(&base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
        !base || start < base || !size || size > UINT64_MAX - start) {
        woplay_core_log(3, "HBL", "Cannot determine original loader heap bounds");
        return;
    }
    const u64 end = start + size;
    u64 gpu{}, ipc{}, uncached{}, borrowed{}, other{};
    unsigned regions{};
    char message[256];
    for (u64 pos = base; pos < end;) {
        MemoryInfo info{};
        u32 page{};
        if (R_FAILED(svcQueryMemory(&info, &page, pos)) || info.addr + info.size <= pos) {
            woplay_core_log(3, "HBL", "Loader heap scan incomplete");
            return;
        }
        const u64 next = info.addr + info.size < end ? info.addr + info.size : end;
        const u64 bytes = next - pos;
        const bool device = info.device_refcount || (info.attr & MemAttr_IsDeviceMapped);
        const bool shared = info.ipc_refcount || (info.attr & MemAttr_IsIpcMapped);
        if (device) gpu += bytes;
        if (shared) ipc += bytes;
        if (info.attr & MemAttr_IsUncached) uncached += bytes;
        if (info.attr & MemAttr_IsBorrowed) borrowed += bytes;
        if (info.type != MemType_Heap || info.perm != Perm_Rw) other += bytes;
        if (device || shared || info.attr || info.type != MemType_Heap || info.perm != Perm_Rw) {
            if (++regions <= 4 && woplay_core_log_enabled(1)) {
                std::snprintf(message, sizeof(message),
                              "%s +0x%llx size=0x%llx attr=0x%x type=%u perm=%u gpu=%u ipc=%u",
                              stage, static_cast<unsigned long long>(pos - base),
                              static_cast<unsigned long long>(bytes), info.attr, info.type,
                              info.perm, info.device_refcount, info.ipc_refcount);
                woplay_core_log(1, "HBL", message);
            }
        }
        pos = next;
    }
    std::snprintf(message, sizeof(message),
                  "%s heap=%zu regions=%u device=%zu ipc=%zu uncached=%zu borrowed=%zu other=%zu bytes",
                  stage, static_cast<size_t>(end - base), regions, static_cast<size_t>(gpu),
                  static_cast<size_t>(ipc), static_cast<size_t>(uncached),
                  static_cast<size_t>(borrowed), static_cast<size_t>(other));
    woplay_core_log(2, "HBL", message);
}
#endif
} // namespace SwitchFrontend

extern "C" [[noreturn]] void __wrap_abort() {
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
}
