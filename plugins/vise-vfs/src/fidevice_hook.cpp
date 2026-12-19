#include "fidevice_hook.hpp"

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_VFS_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#  include "hook_memory.hpp"
#else
#  define VISE_VFS_WIN64 0
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>

namespace vise_vfs {

const char* hook_result_name(HookInstallResult r) noexcept {
    switch (r) {
        case HookInstallResult::Installed:           return "installed";
        case HookInstallResult::AlreadyInstalled:    return "already_installed";
        case HookInstallResult::GameImageNotFound:   return "game_image_not_found";
        case HookInstallResult::LocalDeviceNotReady: return "local_device_not_ready";
        case HookInstallResult::PrologueMismatch:    return "prologue_mismatch";
        case HookInstallResult::ProtectFailed:       return "protect_failed";
        case HookInstallResult::PatchBusy:           return "patch_busy";
        case HookInstallResult::UnsupportedPlatform: return "unsupported_platform";
        default:                                     return "unknown";
    }
}

namespace {

void set_detail(std::string* out, const char* message) noexcept {
    if (out != nullptr && message != nullptr) {
        try {
            *out = message;
        } catch (...) {
        }
    }
}

#if VISE_VFS_WIN64

// Verified GTA VI Xbox Series 1.0.2.1 (game_scarlett_master.exe) fingerprint & RVAs.
constexpr DWORD kScarlettImageSize = 0x0B06D000u;
constexpr DWORD kScarlettTimestamp = 0x6AF783D4u;

constexpr uintptr_t kRvaGetDeviceThunk    = 0x00968480u; // 16-byte jmp thunk + int3 pad
constexpr uintptr_t kRvaGetDeviceBody     = 0x00968490u; // real GetDevice body
constexpr uintptr_t kRvaLocalDeviceInst   = 0x078F5EB0u; // rage::fiDeviceLocal::sm_Instance
constexpr uintptr_t kRvaLocalDeviceVtable = 0x062FDAE0u; // rage::fiDeviceLocal vtable (81 slots)

// Exact 16 bytes at 0x00968480: `jmp +0x0B` (to 0x00968490) followed by 11 x `int3`.
constexpr std::array<uint8_t, 16u> kExpectedGetDeviceThunk = {
    0xE9u, 0x0Bu, 0x00u, 0x00u, 0x00u,
    0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu, 0xCCu
};

using GetDeviceFn = FiDeviceObject* (*)(const char* filename, uint8_t read_only);

namespace hook_memory = vise::core::hook_memory;
constexpr std::size_t kDeviceJumpSize = 5u;

struct HookState {
    std::mutex admission{};
    std::atomic<bool> installed{false};
    std::atomic<uint32_t> in_flight{0u};
    uint8_t* patch_addr = nullptr;
    GetDeviceFn original_body = nullptr;
    std::array<uint8_t, kDeviceJumpSize> jump{};
    FiDeviceHook* owner = nullptr;
    VfsIndex* index = nullptr;
    LooseFileDevice loose_device{};
};

HookState g_hook{};

bool is_readable_region(uintptr_t addr, size_t bytes) noexcept {
    if (addr == 0u || bytes == 0u || addr > std::numeric_limits<uintptr_t>::max() - bytes) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) {
        return false;
    }
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    const uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return (addr + bytes) <= region_end;
}

bool safe_read_bytes(uintptr_t addr, void* dst, size_t len) noexcept {
    if (!is_readable_region(addr, len)) {
        return false;
    }
#if defined(_MSC_VER)
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(addr), len);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
#else
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), dst, len, &got) != 0 &&
           got == len;
#endif
}

bool match_scarlett_image_at(uintptr_t base) noexcept {
    IMAGE_DOS_HEADER dos{};
    if (!safe_read_bytes(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    if (dos.e_lfanew <= 0 || dos.e_lfanew > 0x4000) {
        return false;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (!safe_read_bytes(base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt))) {
        return false;
    }
    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    return nt.OptionalHeader.SizeOfImage == kScarlettImageSize &&
           nt.FileHeader.TimeDateStamp == kScarlettTimestamp;
}

// Last base found, so the early-attach watcher (polling every 1 ms) doesn't walk the
// whole address space on every attempt.
std::atomic<uintptr_t> g_cached_game_base{0u};

uintptr_t find_scarlett_game_base_uncached() noexcept;

uintptr_t find_scarlett_game_base() noexcept {
    const uintptr_t cached = g_cached_game_base.load(std::memory_order_acquire);
    if (cached != 0u && match_scarlett_image_at(cached)) {
        return cached;
    }
    const uintptr_t found = find_scarlett_game_base_uncached();
    g_cached_game_base.store(found, std::memory_order_release);
    return found;
}

uintptr_t find_scarlett_game_base_uncached() noexcept {
    // Fast path: check canonical Xbox/Scarlett load address first
    constexpr uintptr_t kDefaultBase = 0x140000000ULL;
    if (match_scarlett_image_at(kDefaultBase)) {
        return kDefaultBase;
    }

    // Fallback: scan committed allocation bases via VirtualQuery
    uintptr_t cursor = 0x10000u;
    constexpr uintptr_t kMaxUserAddr = 0x00007FFFFFFF0000ULL;
    while (cursor < kMaxUserAddr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi))) {
            break;
        }
        const uintptr_t region_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next = region_base + mbi.RegionSize;
        if (next <= cursor) {
            break;
        }
        if (mbi.State == MEM_COMMIT &&
            reinterpret_cast<uintptr_t>(mbi.AllocationBase) == region_base &&
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0u) {
            if (match_scarlett_image_at(region_base)) {
                return region_base;
            }
        }
        cursor = next;
    }
    return 0u;
}

FiDeviceObject* get_device_detour(const char* filename, uint8_t read_only) {
    GetDeviceFn original = nullptr;
    VfsIndex* index = nullptr;
    {
        std::lock_guard lock(g_hook.admission);
        original = g_hook.original_body;
        if (filename != nullptr && g_hook.installed.load(std::memory_order_relaxed)) {
            index = g_hook.index;
            g_hook.in_flight.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    if (index != nullptr) {
        struct InFlightGuard {
            ~InFlightGuard() noexcept {
                g_hook.in_flight.fetch_sub(1u, std::memory_order_acq_rel);
            }
        } guard;
        try {
            if (index->has_active_overrides() && index->has_override(filename, true)) {
                return g_hook.loose_device.as_device();
            }
        } catch (...) {
            // Fall through to the native device resolver.
        }
    }
    return original(filename, read_only);
}

#endif // VISE_VFS_WIN64

} // namespace

uintptr_t verified_title_base() noexcept {
#if VISE_VFS_WIN64
    return find_scarlett_game_base();
#else
    return 0u;
#endif
}

FiDeviceHook::~FiDeviceHook() noexcept {
    (void)uninstall();
}

HookInstallResult FiDeviceHook::install(VfsIndex* index,
                                        RedirectLogFn log_fn,
                                        void* log_user,
                                        std::string* out_detail) noexcept {
#if !VISE_VFS_WIN64
    (void)index;
    (void)log_fn;
    (void)log_user;
    set_detail(out_detail, "Win64 host required for live RAGE9 fiDevice hook");
    return HookInstallResult::UnsupportedPlatform;
#else
    if (g_hook.installed.load(std::memory_order_acquire)) {
        return HookInstallResult::AlreadyInstalled;
    }
    if (index == nullptr) {
        return HookInstallResult::LocalDeviceNotReady;
    }

    const uintptr_t base = find_scarlett_game_base();
    if (base == 0u) {
        set_detail(out_detail, "GTA VI 1.0.2.1 (game_scarlett_master.exe) image not mapped yet");
        return HookInstallResult::GameImageNotFound;
    }

    // Verify fiDeviceLocal::sm_Instance has completed static initialization
    const uintptr_t local_inst_addr = base + kRvaLocalDeviceInst;
    const uintptr_t expected_vt = base + kRvaLocalDeviceVtable;
    uintptr_t observed_vt = 0u;
    if (!safe_read_bytes(local_inst_addr, &observed_vt, sizeof(observed_vt)) ||
        observed_vt != expected_vt) {
        set_detail(out_detail, "fiDeviceLocal::sm_Instance vtable not initialized yet");
        return HookInstallResult::LocalDeviceNotReady;
    }

    // Verify all 81 vtable slots of fiDeviceLocal are readable
    std::array<void*, kFiDeviceVtableSlotCount> vt_probe{};
    if (!safe_read_bytes(expected_vt, vt_probe.data(), sizeof(vt_probe))) {
        set_detail(out_detail, "fiDeviceLocal vtable unreadable");
        return HookInstallResult::LocalDeviceNotReady;
    }

    // Verify exact 16-byte GetDevice thunk prologue before patching
    const uintptr_t thunk_addr = base + kRvaGetDeviceThunk;
    std::array<uint8_t, 16u> observed_thunk{};
    if (!safe_read_bytes(thunk_addr, observed_thunk.data(), observed_thunk.size()) ||
        observed_thunk != kExpectedGetDeviceThunk) {
        set_detail(out_detail, "fiDevice::GetDevice thunk prologue mismatch at RVA 0x00968480");
        return HookInstallResult::PrologueMismatch;
    }

    std::lock_guard lock(g_hook.admission);
    if (g_hook.installed.load(std::memory_order_relaxed)) {
        return HookInstallResult::AlreadyInstalled;
    }
    if (g_hook.owner != nullptr || g_hook.in_flight.load(std::memory_order_acquire) != 0u) {
        return HookInstallResult::PatchBusy;
    }

    hook_memory::ExecutableBlock relay(thunk_addr);
    int32_t displacement = 0;
    if (relay.data() == nullptr ||
        !hook_memory::rel32(thunk_addr + kDeviceJumpSize,
                            reinterpret_cast<uintptr_t>(relay.data()), displacement)) {
        set_detail(out_detail, "could not allocate a near GetDevice relay");
        return HookInstallResult::ProtectFailed;
    }
    const auto detour = reinterpret_cast<uintptr_t>(&get_device_detour);
    hook_memory::write_abs_jmp64(relay.data(), detour);
    HMODULE module = nullptr;
    if (!relay.make_executable() ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(detour), &module)) {
        set_detail(out_detail, "could not prepare the GetDevice detour");
        return HookInstallResult::ProtectFailed;
    }

    auto* const local_dev = reinterpret_cast<FiDeviceObject*>(local_inst_addr);
    if (!g_hook.loose_device.bind(local_dev, index, log_fn, log_user)) {
        set_detail(out_detail, "failed to bind LooseFileDevice to fiDeviceLocal");
        return HookInstallResult::LocalDeviceNotReady;
    }

    std::array<uint8_t, kDeviceJumpSize> jump{0xE9u};
    std::memcpy(jump.data() + 1u, &displacement, sizeof(displacement));
    auto* const target = reinterpret_cast<uint8_t*>(thunk_addr);
    const auto patch = hook_memory::patch_code(target, kExpectedGetDeviceThunk, 0u, jump);
    if (!patch.committed) {
        (void)g_hook.loose_device.unbind();
        set_detail(out_detail, patch.error);
        return patch.differs_at == hook_memory::no_difference
                   ? HookInstallResult::PatchBusy
                   : HookInstallResult::PrologueMismatch;
    }

    // A caller can still be in the relay after entry restoration.
    relay.retain();
    g_hook.patch_addr = target;
    g_hook.original_body = reinterpret_cast<GetDeviceFn>(base + kRvaGetDeviceBody);
    g_hook.jump = jump;
    g_hook.index = index;
    g_hook.owner = this;
    g_hook.installed.store(true, std::memory_order_release);
    set_detail(out_detail, patch.error != nullptr ? patch.error :
               "hooked rage::fiDevice::GetDevice (RVA 0x00968480 -> body 0x00968490)");
    return HookInstallResult::Installed;
#endif
}

bool FiDeviceHook::uninstall() noexcept {
#if VISE_VFS_WIN64
    bool restored = false;
    {
        std::lock_guard lock(g_hook.admission);
        if (g_hook.owner != this) {
            return true;
        }
        g_hook.installed.store(false, std::memory_order_release);
        const auto result = hook_memory::patch_code(
            g_hook.patch_addr, g_hook.jump, 0u,
            std::span(kExpectedGetDeviceThunk).first<kDeviceJumpSize>());
        restored = result.committed;
    }

    for (int i = 0; i < 100 && g_hook.in_flight.load(std::memory_order_acquire) != 0u; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    const bool wrapper_drained = g_hook.loose_device.unbind();
    if (restored) {
        std::lock_guard lock(g_hook.admission);
        g_hook.patch_addr = nullptr;
        g_hook.owner = nullptr;
    }
    return restored && wrapper_drained && g_hook.in_flight.load(std::memory_order_acquire) == 0u;
#else
    return true;
#endif
}

bool FiDeviceHook::installed() const noexcept {
#if VISE_VFS_WIN64
    return g_hook.installed.load(std::memory_order_acquire);
#else
    return false;
#endif
}

} // namespace vise_vfs
