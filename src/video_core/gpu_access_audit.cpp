// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include <optional>
#include <vector>
#include <cstdlib>
#include <mutex>
#include "common/assert.h"
#include "common/logging/log.h"
#include "core/memory.h"
#include "video_core/gpu_access_audit.h"

#if defined(__linux__) && defined(__x86_64__)
#include <csignal>
#include <ucontext.h>
#include <unistd.h>
#include <sys/mman.h>
#define AUDIT_SUPPORTED 1
#endif

namespace VideoCore {

#ifdef AUDIT_SUPPORTED

namespace {

struct Region {
    PAddr paddr;
    u8* host;
    u32 size;
};

GpuAccessAudit* active_audit = nullptr;
struct sigaction previous_action {};
std::once_flag install_once;

constexpr std::size_t HostPage = 4096;

u8* PageDown(u8* p) {
    return reinterpret_cast<u8*>(reinterpret_cast<uintptr_t>(p) & ~(HostPage - 1));
}

} // Anonymous namespace

struct GpuAccessAudit::Impl {
    std::array<Region, 2> regions{};
    std::vector<u8> allowed;   // per guest page: 1 read, 2 write
    std::vector<u8> written;   // guest pages some GPU operation wrote
    std::vector<std::pair<u32, bool>> strays;
    u64 operations = 0;
    u64 stray_pages = 0;
    u32 total_pages = 0;

};

static void OnFault(int sig, siginfo_t* info, void* context) {
    GpuAccessAudit* audit = active_audit;
    u8* const addr = static_cast<u8*>(info->si_addr);
    if (audit && audit->Handle(addr, (static_cast<ucontext_t*>(context)
                                          ->uc_mcontext.gregs[REG_ERR] & 2) != 0)) {
        return;
    }
    if (previous_action.sa_flags & SA_SIGINFO) {
        previous_action.sa_sigaction(sig, info, context);
    } else if (previous_action.sa_handler != SIG_DFL && previous_action.sa_handler != SIG_IGN) {
        previous_action.sa_handler(sig);
    } else {
        signal(sig, SIG_DFL);
        raise(sig);
    }
}

bool GpuAccessAudit::Enabled() {
    static const bool enabled = std::getenv("AZAHAR_GPU_AUDIT") != nullptr;
    return enabled;
}

GpuAccessAudit::GpuAccessAudit(Memory::MemorySystem& memory) : impl{std::make_unique<Impl>()} {
    impl->regions[0] = {Memory::FCRAM_PADDR, memory.GetPhysicalPointer(Memory::FCRAM_PADDR),
                        Memory::FCRAM_N3DS_SIZE};
    impl->regions[1] = {Memory::VRAM_PADDR, memory.GetPhysicalPointer(Memory::VRAM_PADDR),
                        Memory::VRAM_SIZE};
    impl->total_pages = (Memory::FCRAM_N3DS_SIZE + Memory::VRAM_SIZE) / Memory::CITRA_PAGE_SIZE;
    impl->allowed.assign(impl->total_pages, 0);
    impl->written.assign(impl->total_pages, 0);
    std::call_once(install_once, [] {
        struct sigaction action {};
        action.sa_sigaction = OnFault;
        action.sa_flags = SA_SIGINFO | SA_NODEFER;
        sigemptyset(&action.sa_mask);
        sigaction(SIGSEGV, &action, &previous_action);
    });
}

GpuAccessAudit::~GpuAccessAudit() {
    LOG_INFO(HW_GPU, "GPU access audit: {} operations, {} stray pages", impl->operations,
             impl->stray_pages);
}

// Guest page index over FCRAM then VRAM.
static std::optional<u32> GuestPage(const std::array<Region, 2>& regions, PAddr paddr) {
    if (paddr >= regions[0].paddr && paddr < regions[0].paddr + regions[0].size) {
        return (paddr - regions[0].paddr) / Memory::CITRA_PAGE_SIZE;
    }
    if (paddr >= regions[1].paddr && paddr < regions[1].paddr + regions[1].size) {
        return (regions[0].size + paddr - regions[1].paddr) / Memory::CITRA_PAGE_SIZE;
    }
    return std::nullopt;
}

void GpuAccessAudit::Begin(const Pica::Footprint& footprint,
                           std::span<const Pica::MemoryRange> extra_reads) {
    auto& allowed = impl->allowed;
    std::fill(allowed.begin(), allowed.end(), 0);
    const auto allow = [&](const Pica::MemoryRange& range, u8 mode) {
        const u64 end = static_cast<u64>(range.addr) + range.size;
        for (u64 p = range.addr & ~(Memory::CITRA_PAGE_SIZE - 1); p < end;
             p += Memory::CITRA_PAGE_SIZE) {
            if (const auto page = GuestPage(impl->regions, static_cast<PAddr>(p))) {
                allowed[*page] |= mode;
            }
        }
    };
    for (const auto& r : footprint.reads) {
        allow(r, 1);
    }
    for (const auto& r : footprint.streams) {
        allow(r, 1);
    }
    for (const auto& r : extra_reads) {
        allow(r, 1);
    }
    for (const auto& r : footprint.writes) {
        allow(r, 3);
    }

    active_audit = this;
    for (const auto& region : impl->regions) {
        u8* const start = PageDown(region.host);
        u8* const end = region.host + region.size;
        mprotect(start, end - start, PROT_NONE);
    }
    // Open the host pages under each allowed guest page, and those of pages GPU work wrote
    // before, whose data the rasterizer cache may write back.
    for (u32 page = 0; page < impl->total_pages; ++page) {
        const u8 mode = allowed[page] | (impl->written[page] ? 3 : 0);
        if (mode == 0) {
            continue;
        }
        const bool in_vram = page * Memory::CITRA_PAGE_SIZE >= impl->regions[0].size;
        const Region& region = impl->regions[in_vram ? 1 : 0];
        const u32 offset = page * Memory::CITRA_PAGE_SIZE - (in_vram ? impl->regions[0].size : 0);
        u8* const first = PageDown(region.host + offset);
        u8* const last = PageDown(region.host + offset + Memory::CITRA_PAGE_SIZE - 1);
        mprotect(first, last - first + HostPage, (mode & 2) ? PROT_READ | PROT_WRITE : PROT_READ);
    }
    for (const auto& r : footprint.writes) {
        const u64 end = static_cast<u64>(r.addr) + r.size;
        for (u64 p = r.addr & ~(Memory::CITRA_PAGE_SIZE - 1); p < end;
             p += Memory::CITRA_PAGE_SIZE) {
            if (const auto page = GuestPage(impl->regions, static_cast<PAddr>(p))) {
                impl->written[*page] = 1;
            }
        }
    }
}

bool GpuAccessAudit::Handle(u8* addr, bool write) {
    for (u32 i = 0; i < impl->regions.size(); ++i) {
        const Region& region = impl->regions[i];
        if (addr < PageDown(region.host) || addr >= region.host + region.size) {
            continue;
        }
        const u32 offset = addr < region.host ? 0 : static_cast<u32>(addr - region.host);
        const u32 page = (i == 1 ? impl->regions[0].size : 0) / Memory::CITRA_PAGE_SIZE +
                         offset / Memory::CITRA_PAGE_SIZE;
        if (impl->strays.size() < 4096) {
            impl->strays.emplace_back(page, write);
        }
        u8* const host_page = PageDown(addr);
        mprotect(host_page, HostPage, PROT_READ | PROT_WRITE);
        return true;
    }
    return false;
}

void GpuAccessAudit::End(std::string_view what) {
    for (const auto& region : impl->regions) {
        u8* const start = PageDown(region.host);
        u8* const end = region.host + region.size;
        mprotect(start, end - start, PROT_READ | PROT_WRITE);
    }
    active_audit = nullptr;
    impl->operations++;
    if (impl->strays.empty()) {
        return;
    }
    std::sort(impl->strays.begin(), impl->strays.end());
    impl->strays.erase(std::unique(impl->strays.begin(), impl->strays.end()), impl->strays.end());
    impl->stray_pages += impl->strays.size();
    const auto paddr = [this](u32 page) {
        const u32 fcram_pages = impl->regions[0].size / Memory::CITRA_PAGE_SIZE;
        return page < fcram_pages ? impl->regions[0].paddr + page * Memory::CITRA_PAGE_SIZE
                                  : impl->regions[1].paddr + (page - fcram_pages) * Memory::CITRA_PAGE_SIZE;
    };
    if (impl->stray_pages <= 200) {
        for (const auto& [page, write] : impl->strays) {
            LOG_ERROR(HW_GPU, "GPU access audit: {} {} page 0x{:08X} outside its footprint", what,
                      write ? "wrote" : "read", paddr(page));
        }
    }
    impl->strays.clear();
}

#else

struct GpuAccessAudit::Impl {};

bool GpuAccessAudit::Enabled() {
    return false;
}
GpuAccessAudit::GpuAccessAudit(Memory::MemorySystem&) {}
GpuAccessAudit::~GpuAccessAudit() = default;
void GpuAccessAudit::Begin(const Pica::Footprint&, std::span<const Pica::MemoryRange>) {}
bool GpuAccessAudit::Handle(u8*, bool) {
    return false;
}
void GpuAccessAudit::End(std::string_view) {}

#endif

} // namespace VideoCore
