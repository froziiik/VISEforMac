#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif

#include "linux_frame_tick.hpp"
#include "linux_inline_hook.hpp"
#include "linux_pdata_scanner.hpp"
#include "linux_worker_boot.hpp"
#include "proc_maps_parser.hpp"

#include <vise/core_config.hpp>
#include <vise/core_runtime.h>
#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/mod_package.hpp>
#include <vise/offline_core.hpp>
#include <vise/plugin_worker.hpp>
#include <vise/profile.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__linux__)
#  include <cerrno>
#  include <cstdio>
#  include <dlfcn.h>
#  include <errno.h>
#  include <fcntl.h>
#  include <link.h>
#  include <pthread.h>
#  include <sched.h>
#  include <sys/syscall.h>
#  include <sys/uio.h>
#  include <unistd.h>
#  if defined(__x86_64__)
#    include <asm/prctl.h>
#  endif
#endif

static_assert(offsetof(vise_core_status_info_t, tick_count) == VISE_CORE_STATUS_INFO_V1_SIZE);
static_assert(sizeof(vise_core_status_info_t) == 40u);
static_assert(vise::core::NativeCallContext::max_native_args == VISE_NATIVE_MAX_ARGS);
static_assert(VISE_NATIVE_MAX_ARGS == 32u);

#if defined(__GNUC__) || defined(__clang__)
#  define VISE_INTERPOSE __attribute__((visibility("default"), used))
#else
#  define VISE_INTERPOSE
#endif

#if defined(__linux__)
// dl_iterate_phdr takes a C function pointer. A C++-linkage callback is a
// pedantic error, and extern "C" inside an anonymous namespace is ill-formed.
// Keep this callback at global scope. Do not cast the function pointer.
struct ViseLinuxRuntimeLibs {
    char asan[4096];
    char libc[4096];
    char pthread[4096];
};

static void vise_linux_copy_runtime_path(char* dest, std::size_t dest_size, const char* src) noexcept
{
    if (dest == nullptr || dest_size == 0)
        return;
    if (dest[0] != '\0')
        return;
    std::size_t i = 0;
    if (src != nullptr) {
        for (; i + 1 < dest_size && src[i] != '\0'; ++i)
            dest[i] = src[i];
    }
    dest[i] = '\0';
}

static bool vise_linux_starts_with(const char* text, const char* prefix) noexcept
{
    if (text == nullptr || prefix == nullptr)
        return false;
    for (std::size_t i = 0; prefix[i] != '\0'; ++i) {
        if (text[i] != prefix[i])
            return false;
    }
    return true;
}

extern "C" __attribute__((visibility("hidden"))) int vise_linux_note_runtime_lib(
    struct dl_phdr_info* info,
    size_t,
    void* raw)
{
    if (info == nullptr || raw == nullptr || info->dlpi_name == nullptr || info->dlpi_name[0] == '\0')
        return 0;
    auto* libs = static_cast<ViseLinuxRuntimeLibs*>(raw);
    const char* path = info->dlpi_name;
    const char* base = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '/')
            base = p + 1;
    }
    if (vise_linux_starts_with(base, "libasan.so") || vise_linux_starts_with(base, "libclang_rt.asan"))
        vise_linux_copy_runtime_path(libs->asan, sizeof(libs->asan), path);
    else if (vise_linux_starts_with(base, "libc.so") || vise_linux_starts_with(base, "libc.musl-"))
        vise_linux_copy_runtime_path(libs->libc, sizeof(libs->libc), path);
    else if (vise_linux_starts_with(base, "libpthread.so"))
        vise_linux_copy_runtime_path(libs->pthread, sizeof(libs->pthread), path);
    return 0;
}

// pthread_atfork's child handler is a C function. The body is defined after
// the anonymous namespace so it can see the passthrough flag.
extern "C" __attribute__((visibility("hidden"))) void vise_linux_atfork_child_passthrough();
#endif

namespace {

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#  define VISE_MS_ABI __attribute__((ms_abi))
#else
#  define VISE_MS_ABI
#endif

// Exact GTA VI native handler argument block (matches core/src/core_dll.cpp).
struct Gta6NativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t pad;
};

static_assert(sizeof(Gta6NativeCallCtx) == 24u);
static_assert(offsetof(Gta6NativeCallCtx, arg_count) == 16u);

using Gta6NativeHandlerFn = void(VISE_MS_ABI*)(Gta6NativeCallCtx*);
using Gta6ScriptInterpFn = void(VISE_MS_ABI*)(void*);

std::atomic<int32_t> g_state{VISE_CORE_STOPPED};
std::atomic<uint32_t> g_loaded_plugins{0u};
std::atomic<uint32_t> g_failed_plugins{0u};
std::atomic<uint32_t> g_reloadable_plugins{0u};
std::atomic<uint64_t> g_matched_image_base{0u};
std::atomic<uint64_t> g_tick_count{0u};
std::atomic<uint32_t> g_luau_watch_active{0u};
std::atomic<bool> g_skip_tls_check{false};

std::mutex g_core_dispatch_mutex{};

struct LiveScriptBridge {
    std::atomic<bool> active{false};
    std::atomic<uint32_t> in_detour{0u};
    std::atomic_flag dispatch_lock{};
    std::atomic<void*> original_interp{nullptr};
    std::atomic<vise::offline::Core*> core{nullptr};
    std::chrono::steady_clock::duration tick_interval{};
    std::chrono::steady_clock::time_point last_tick{};
    std::chrono::steady_clock::time_point next_tick{};
    std::atomic<uint64_t> total_ticks{0u};
    bool initialized_clock = false;
    // game_tick = frame: tick once per game frame number instead of at tick_hz.
    bool every_frame = false;
    vise::linux_preload::FrameTickState frame_tick{};
};

constexpr uint64_t kGetFrameCountHash = 0x030EFF3E882056A7ull;  // MISC::GET_FRAME_COUNT
// Script threads of one frame run within a few milliseconds; after the first tick a new
// frame number only counts once this long has passed since the last tick.
constexpr auto kMinFrameGap = std::chrono::milliseconds(1);

// The game's frame number through the core's native registry (the live native
// path is fault-guarded). Empty when the native is not registered or fails.
std::optional<uint32_t> read_game_frame_count(const vise::offline::Core& core) noexcept
{
    const auto* registry = core.native_registry();
    if (!registry || !registry->contains(kGetFrameCountHash))
        return std::nullopt;
    vise::core::NativeCallContext ctx{};
    if (registry->invoke(kGetFrameCountHash, ctx) != VISE_OK || ctx.return_count < 1u)
        return std::nullopt;
    return static_cast<uint32_t>(ctx.returns[0]);
}

LiveScriptBridge g_script_bridge{};

// -----------------------------------------------------------------------------
// Safe process memory reads & title TEB/TLS probe
// (uses shared vise::core::invoke_guarded POSIX signal guard stack so nested
//  plugin ticks + native trampolines unwind cleanly without clobbering frames)
// -----------------------------------------------------------------------------

bool safe_read_self_memory(uint64_t address, void* out, std::size_t length) noexcept
{
    if (address == 0u || out == nullptr || length == 0u)
        return false;
    if (length > static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()))
        return false;

#if defined(__linux__)
    {
        struct iovec local_iov{};
        local_iov.iov_base = out;
        local_iov.iov_len = length;

        struct iovec remote_iov{};
        remote_iov.iov_base = reinterpret_cast<void*>(static_cast<std::uintptr_t>(address));
        remote_iov.iov_len = length;

        ssize_t read_bytes = -1;
        do {
            errno = 0;
            read_bytes = process_vm_readv(getpid(), &local_iov, 1, &remote_iov, 1, 0);
        } while (read_bytes < 0 && errno == EINTR);
        if (read_bytes == static_cast<ssize_t>(length))
            return true;
        if (read_bytes != -1 || (errno != EPERM && errno != ENOSYS))
            return false;
    }
#endif

    struct CopyCtx {
        uint64_t src;
        void* dst;
        std::size_t len;
    } ctx{address, out, length};

    const auto report = vise::core::invoke_guarded(
        [](void* raw) {
            const auto& c = *static_cast<const CopyCtx*>(raw);
            std::memcpy(c.dst,
                        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(c.src)),
                        c.len);
        },
        &ctx);
    return !report.faulted;
}

bool has_valid_title_thread_tls() noexcept
{
    if (g_skip_tls_check.load(std::memory_order_relaxed))
        return true;

#if defined(__linux__) && defined(__x86_64__) && defined(SYS_arch_prctl) && defined(ARCH_GET_GS)
    unsigned long gs_base = 0u;
    if (syscall(SYS_arch_prctl, ARCH_GET_GS, &gs_base) != 0 || gs_base == 0u)
        return false;

    uint64_t tls_array_addr = 0u;
    if (!safe_read_self_memory(static_cast<uint64_t>(gs_base) + 0x58u,
                               &tls_array_addr,
                               sizeof(tls_array_addr)) ||
        tls_array_addr == 0u) {
        return false;
    }

    uint64_t slot0 = 0u;
    if (!safe_read_self_memory(tls_array_addr, &slot0, sizeof(slot0)) || slot0 == 0u)
        return false;

    uint32_t thread_id = 0xFFFFFFFFu;
    if (!safe_read_self_memory(slot0 + 0x1454u, &thread_id, sizeof(thread_id)))
        return false;

    return thread_id != 0xFFFFFFFFu;
#else
    return false;
#endif
}

// -----------------------------------------------------------------------------
// Fault-tolerant live .pdata scanning & native hash verification
// -----------------------------------------------------------------------------

bool verify_live_gta6_native_handler(uint64_t handler_addr,
                                     uint64_t image_base,
                                     uint32_t image_size,
                                     uint64_t expected_hash) noexcept
{
    if (handler_addr < image_base || image_size == 0u || expected_hash == 0u)
        return false;
    if (image_base > std::numeric_limits<uint64_t>::max() - image_size)
        return false;
    const uint64_t rva = handler_addr - image_base;
    if (rva >= image_size)
        return false;

    struct VerifyCtx {
        const uint8_t* entry;
        const uint8_t* image_begin;
        const uint8_t* image_end;
        uint64_t expected_hash;
        bool matched;
    };

    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<std::uintptr_t>(image_base));
    VerifyCtx ctx{
        image_begin + rva,
        image_begin,
        image_begin + image_size,
        expected_hash,
        false,
    };

    const auto report = vise::core::invoke_guarded(
        [](void* raw) {
            auto& c = *static_cast<VerifyCtx*>(raw);
            uint64_t extracted = 0u;
            c.matched = vise::linux_preload::extract_gta6_native_hash_from_stub(
                c.entry, c.image_begin, c.image_end, c.expected_hash, extracted);
        },
        &ctx);
    return !report.faulted && ctx.matched;
}

struct DiscoveredLiveHandler {
    uint64_t hash = 0u;
    void* handler_addr = nullptr;
};

std::vector<DiscoveredLiveHandler> discover_live_pdata_natives(uint64_t image_base,
                                                               uint32_t image_size)
{
    std::vector<DiscoveredLiveHandler> discovered;
    if (image_base == 0u || image_size < 4096u ||
        image_base > std::numeric_limits<uint64_t>::max() - image_size) {
        return discovered;
    }

    std::array<uint8_t, 4096> header_buf{};
    if (!safe_read_self_memory(image_base, header_buf.data(), header_buf.size()))
        return discovered;

    const auto dir = vise::linux_preload::parse_pe64_pdata_directory(header_buf);
    if (!dir.has_value())
        return discovered;
    if (dir->exception_rva >= image_size || dir->exception_size > (image_size - dir->exception_rva))
        return discovered;

    const std::size_t entry_count =
        static_cast<std::size_t>(dir->exception_size) /
        sizeof(vise::linux_preload::PeRuntimeFunction);
    if (entry_count == 0u)
        return discovered;

    std::vector<vise::linux_preload::PeRuntimeFunction> pdata_table(entry_count);
    if (!safe_read_self_memory(image_base + dir->exception_rva,
                               pdata_table.data(),
                               entry_count * sizeof(vise::linux_preload::PeRuntimeFunction))) {
        return discovered;
    }

    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<std::uintptr_t>(image_base));
    const uint8_t* image_end = image_begin + image_size;

    struct BatchCtx {
        const uint8_t* image_begin = nullptr;
        const uint8_t* image_end = nullptr;
        uint32_t image_size = 0u;
        const vise::linux_preload::PeRuntimeFunction* table = nullptr;
        std::size_t entry_count = 0u;
        std::atomic<std::size_t> cursor{0u};
        DiscoveredLiveHandler* out_buffer = nullptr;
        std::size_t out_capacity = 0u;
        std::atomic<std::size_t> out_count{0u};
    };

    constexpr std::size_t max_faults = 64u;
    std::size_t faults = 0u;
    std::size_t cursor = 0u;
    std::array<DiscoveredLiveHandler, 256> batch{};

    while (cursor < entry_count && faults < max_faults) {
        BatchCtx scan_ctx{};
        scan_ctx.image_begin = image_begin;
        scan_ctx.image_end = image_end;
        scan_ctx.image_size = image_size;
        scan_ctx.table = pdata_table.data();
        scan_ctx.entry_count = entry_count;
        scan_ctx.cursor.store(cursor, std::memory_order_relaxed);
        scan_ctx.out_buffer = batch.data();
        scan_ctx.out_capacity = batch.size();
        scan_ctx.out_count.store(0u, std::memory_order_relaxed);

        const auto report = vise::core::invoke_guarded(
            [](void* raw) {
                auto& c = *static_cast<BatchCtx*>(raw);
                std::size_t idx_cur = c.cursor.load(std::memory_order_relaxed);
                std::size_t out_cur = c.out_count.load(std::memory_order_relaxed);

                while (idx_cur < c.entry_count && out_cur < c.out_capacity) {
                    const std::size_t idx = idx_cur++;
                    c.cursor.store(idx_cur, std::memory_order_relaxed);

                    const uint32_t begin_rva = c.table[idx].begin_address;
                    const uint32_t end_rva = c.table[idx].end_address;
                    if (begin_rva == 0u || begin_rva >= c.image_size || end_rva <= begin_rva)
                        continue;

                    const uint8_t* entry_ptr = c.image_begin + begin_rva;
                    const uint8_t* function_end =
                        end_rva < c.image_size ? c.image_begin + end_rva : c.image_end;
                    uint64_t hash = 0u;
                    if (vise::linux_preload::extract_gta6_native_hash_from_stub(
                            entry_ptr, c.image_begin, c.image_end, 0u, hash, function_end)) {
                        c.out_buffer[out_cur++] = DiscoveredLiveHandler{
                            hash,
                            const_cast<uint8_t*>(entry_ptr),
                        };
                        c.out_count.store(out_cur, std::memory_order_relaxed);
                    }
                }
            },
            &scan_ctx);

        const std::size_t produced =
            std::min<std::size_t>(scan_ctx.out_count.load(std::memory_order_relaxed),
                                  batch.size());
        for (std::size_t i = 0u; i < produced; ++i)
            discovered.push_back(batch[i]);

        const std::size_t next_cursor = scan_ctx.cursor.load(std::memory_order_relaxed);
        if (report.faulted) {
            ++faults;
            cursor = (next_cursor > cursor) ? next_cursor : (cursor + 1u);
        } else {
            cursor = next_cursor;
            if (produced == 0u && cursor < entry_count)
                break;
        }
    }

    return discovered;
}

// -----------------------------------------------------------------------------
// ABI 1.1 live native trampoline & script-thread inline detour (ms_abi boundary)
// -----------------------------------------------------------------------------

template <typename FnPtr>
void* fn_to_ptr(FnPtr fn) noexcept
{
    void* ptr = nullptr;
    static_assert(sizeof(FnPtr) == sizeof(void*));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

// Non-template helpers for ms_abi function pointers so GCC does not strip
// __attribute__((ms_abi)) or emit -Wignored-attributes on template arguments.
Gta6NativeHandlerFn ptr_to_native_handler(void* ptr) noexcept
{
    Gta6NativeHandlerFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&fn, &ptr, sizeof(fn));
    return fn;
}

Gta6ScriptInterpFn ptr_to_script_interp(void* ptr) noexcept
{
    Gta6ScriptInterpFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&fn, &ptr, sizeof(fn));
    return fn;
}

void* script_interp_to_ptr(Gta6ScriptInterpFn fn) noexcept
{
    void* ptr = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

struct LiveNativeInvokeCtx {
    Gta6NativeHandlerFn handler = nullptr;
    Gta6NativeCallCtx* call_ctx = nullptr;
};

void invoke_gta6_native_thunk(void* raw)
{
    const auto& ctx = *static_cast<const LiveNativeInvokeCtx*>(raw);
    ctx.handler(ctx.call_ctx);
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept;

vise_status_t live_gta6_native_trampoline(void* user,
                                          vise::core::NativeCallContext& ctx) noexcept
{
    const Gta6NativeHandlerFn handler = ptr_to_native_handler(user);
    if (!handler)
        return VISE_ERR_INTERNAL;
    if (!has_valid_title_thread_tls())
        return VISE_ERR_UNAVAILABLE;

    // Keep 32-byte alignment and 128-byte (16-qword) return scratch capacity to
    // protect against GTA VI AVX2 multi-cell struct-returning handlers (up to 80B).
    alignas(32) uint64_t args_buf[vise::core::NativeCallContext::max_native_args]{};
    alignas(32) uint64_t res_buf[16]{};
    static_assert(sizeof(res_buf) / sizeof(res_buf[0]) >=
                  vise::core::NativeCallContext::max_native_returns);

    const uint32_t count =
        ctx.arg_count <= vise::core::NativeCallContext::max_native_args
            ? ctx.arg_count
            : static_cast<uint32_t>(vise::core::NativeCallContext::max_native_args);
    for (uint32_t i = 0u; i < count; ++i)
        args_buf[i] = ctx.args[i];

    Gta6NativeCallCtx native_ctx{
        args_buf,
        res_buf,
        static_cast<int32_t>(count),
        0,
    };
    LiveNativeInvokeCtx invoke_ctx{handler, &native_ctx};
    const auto report = vise::core::invoke_guarded(&invoke_gta6_native_thunk, &invoke_ctx);
    if (report.faulted) {
        log_runtime_fault("live native trampoline faulted", user, report);
        return VISE_ERR_INTERNAL;
    }

    ctx.return_count = static_cast<uint32_t>(vise::core::NativeCallContext::max_native_returns);
    for (uint32_t i = 0u; i < ctx.return_count; ++i)
        ctx.returns[i] = res_buf[i];
    return VISE_OK;
}

void VISE_MS_ABI script_tick_detour(void* script_thread)
{
    g_script_bridge.in_detour.fetch_add(1u, std::memory_order_acq_rel);
    struct DetourScopeGuard {
        ~DetourScopeGuard() noexcept
        {
            g_script_bridge.in_detour.fetch_sub(1u, std::memory_order_acq_rel);
        }
    } detour_guard{};

    const Gta6ScriptInterpFn orig =
        ptr_to_script_interp(g_script_bridge.original_interp.load(std::memory_order_acquire));
    if (orig)
        orig(script_thread);

    if (!g_script_bridge.active.load(std::memory_order_acquire))
        return;

    thread_local bool in_vise_tick = false;
    if (in_vise_tick)
        return;

    if (g_script_bridge.dispatch_lock.test_and_set(std::memory_order_acquire))
        return;

    struct DispatchScopeGuard {
        bool& reentrancy_flag;
        ~DispatchScopeGuard() noexcept
        {
            reentrancy_flag = false;
            g_script_bridge.dispatch_lock.clear(std::memory_order_release);
        }
    } guard{in_vise_tick};

    if (g_script_bridge.active.load(std::memory_order_acquire) &&
        g_script_bridge.core.load(std::memory_order_acquire) != nullptr) {
        const auto now = std::chrono::steady_clock::now();
        if (!g_script_bridge.initialized_clock) {
            g_script_bridge.last_tick = now;
            g_script_bridge.next_tick = now;
            g_script_bridge.initialized_clock = true;
        }
        bool due = now >= g_script_bridge.next_tick;
        std::optional<uint32_t> game_frame;
        // game_tick = frame: due when the game's frame number has moved on since the
        // last tick, whether or not tick_interval has passed. Without a frame number
        // (native missing or failed) the tick_interval deadline above still applies.
        // The first tick reads it too, so a second visit in that frame does not tick.
        const bool gap_ok = now - g_script_bridge.last_tick >= kMinFrameGap;
        if (g_script_bridge.every_frame && (gap_ok || !g_script_bridge.frame_tick.frame_known) &&
            has_valid_title_thread_tls()) {
            // Under the dispatch mutex, as the dispatch below: shutdown clears `core`
            // under it, so a detour that outlives shutdown's drain wait never reads
            // through a released Core. Released before the dispatch block takes it.
            std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
            if (auto* frame_core = g_script_bridge.core.load(std::memory_order_acquire);
                g_script_bridge.active.load(std::memory_order_acquire) && frame_core != nullptr) {
                game_frame = read_game_frame_count(*frame_core);
                due = vise::linux_preload::frame_tick_due(due, game_frame,
                                                          g_script_bridge.frame_tick, gap_ok);
            }
        }
        if (due && has_valid_title_thread_tls()) {
            const double raw_dt =
                std::chrono::duration<double>(now - g_script_bridge.last_tick).count();
            g_script_bridge.last_tick = now;
            const double dt_seconds = std::clamp(raw_dt, 0.001, 0.25);

            in_vise_tick = true;
            try {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                if (auto* active_core = g_script_bridge.core.load(std::memory_order_acquire);
                    g_script_bridge.active.load(std::memory_order_acquire) &&
                    active_core != nullptr) {
                    (void)active_core->dispatch(dt_seconds);
                }
            } catch (...) {
            }
            in_vise_tick = false;

            const uint64_t ticks =
                g_script_bridge.total_ticks.fetch_add(1u, std::memory_order_relaxed) + 1u;
            g_tick_count.store(ticks, std::memory_order_relaxed);
            g_script_bridge.next_tick = now + g_script_bridge.tick_interval;
            vise::linux_preload::note_frame_tick(g_script_bridge.frame_tick, game_frame);
        }
    }
}

// -----------------------------------------------------------------------------
// Formatting & filesystem helpers
// -----------------------------------------------------------------------------

std::string path_to_utf8(const std::filesystem::path& path)
{
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::filesystem::path utf8_to_path(std::string_view utf8)
{
    std::u8string u8;
    u8.reserve(utf8.size());
    for (char ch : utf8)
        u8.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
    return std::filesystem::path(u8);
}

std::string format_hex_u32(uint32_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x00000000";
    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned shift = static_cast<unsigned>((7u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string format_hex_u64(uint64_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x0000000000000000";
    for (std::size_t i = 0u; i < 16u; ++i) {
        const unsigned shift = static_cast<unsigned>((15u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string_view log_level_label(vise_log_level_t level) noexcept
{
    switch (level) {
    case VISE_LOG_TRACE: return "TRACE";
    case VISE_LOG_DEBUG: return "DEBUG";
    case VISE_LOG_INFO:  return "INFO";
    case VISE_LOG_WARN:  return "WARN";
    case VISE_LOG_ERROR: return "ERROR";
    default:             return "INFO";
    }
}

bool read_text_file_bounded(const std::filesystem::path& path,
                            std::size_t max_bytes,
                            std::string& out_contents,
                            std::string& out_error)
{
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        out_error = "path is a directory";
        return false;
    }

    std::ifstream stream(path, std::ios::in | std::ios::binary);
    if (!stream.is_open()) {
        out_error = "failed to open file";
        return false;
    }

    out_contents.clear();
    std::array<char, 4096> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = stream.gcount();
        if (count > 0) {
            const auto chunk_size = static_cast<std::size_t>(count);
            if (chunk_size > max_bytes || out_contents.size() > max_bytes - chunk_size) {
                out_contents.clear();
                out_error = "file exceeds maximum supported size";
                return false;
            }
            out_contents.append(buffer.data(), chunk_size);
        }
    }

    if (stream.bad()) {
        out_contents.clear();
        out_error = "failed to read file";
        return false;
    }
    return true;
}

std::string format_config_summary(const vise::core::CoreConfig& config)
{
    return "tick_hz=" + std::to_string(config.tick_hz) +
           " game_tick=" + std::string(config.game_tick == vise::core::GameTick::frame ? "frame" : "fixed") +
           " enable_plugin_watch=" + (config.enable_plugin_watch ? "true" : "false") +
           " poll_interval_ms=" + std::to_string(config.poll_interval_ms) +
           " log_level=" + std::string(log_level_label(config.min_log_level)) +
           " enable_luau_watch=" + std::string(config.enable_luau_watch ? "true" : "false") +
           " profiles_dir='" + config.profiles_dir +
           "' plugins_dir='" + config.plugins_dir +
           "' scripts_dir='" + config.scripts_dir + "'";
}

std::optional<std::filesystem::path> self_shared_object_directory()
{
#if defined(__linux__)
    Dl_info info{};
    if (dladdr(fn_to_ptr(&self_shared_object_directory), &info) != 0 &&
        info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        std::error_code ec;
        std::filesystem::path so_path(info.dli_fname);
        if (!so_path.is_absolute())
            so_path = std::filesystem::absolute(so_path, ec);
        if (!ec && !so_path.empty())
            return so_path.parent_path();
    }
#endif
    return std::nullopt;
}

// -----------------------------------------------------------------------------
// Linux LD_PRELOAD Core Runtime
// -----------------------------------------------------------------------------

// Armed only when the constructor defers the worker. Explicit bootstrap and
// the deferred trigger both disarm it under the lifecycle lock.
vise::linux_preload::DeferredWorkerGate g_worker_gate{};

#if defined(__linux__)
// Defined with the interposers below. bootstrap calls this before std::thread
// so a dlopen'd libvise_core.so can find libc pthread_create without RTLD_NEXT.
void cache_libc_interpose_targets(bool allow_module_lookup) noexcept;
#endif

class LinuxCoreRuntime {
public:
    LinuxCoreRuntime() = default;

    ~LinuxCoreRuntime()
    {
        if (worker_.joinable())
            worker_.detach();
    }

    LinuxCoreRuntime(const LinuxCoreRuntime&) = delete;
    LinuxCoreRuntime& operator=(const LinuxCoreRuntime&) = delete;

    int bootstrap(std::string_view root_override)
    {
        // Raise the reentrancy depth before any pthread_create. std::thread
        // below calls pthread_create, and that interposer must not re-enter
        // bootstrap on this thread (lifecycle_mutex_ is not recursive).
        struct WorkerBootstrapDepth {
            bool pushed = false;
            WorkerBootstrapDepth() noexcept
            {
                if (!g_worker_gate.in_bootstrap()) {
                    g_worker_gate.enter_bootstrap();
                    pushed = true;
                }
            }
            ~WorkerBootstrapDepth()
            {
                if (pushed)
                    g_worker_gate.leave_bootstrap();
            }
        } depth_guard;

#if defined(__linux__)
        // Resolve the real pthread_create before std::thread runs. Inside this
        // DSO Clang binds pthread_create to our interposer, and dlsym(RTLD_NEXT)
        // is NULL when the host dlopen'd us after libc.
        cache_libc_interpose_targets(true);
#endif

        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        g_worker_gate.disarm();
        if (active_)
            return 1;

        std::filesystem::path root_path;
        if (!root_override.empty()) {
            root_path = utf8_to_path(root_override);
        } else if (const char* env_root = std::getenv("VISE_ROOT_DIR");
                   env_root != nullptr && env_root[0] != '\0') {
            root_path = utf8_to_path(env_root);
        } else if (const auto self_dir = self_shared_object_directory();
                   self_dir.has_value() && !self_dir->empty()) {
            root_path = *self_dir;
        } else {
            std::error_code cwd_ec;
            root_path = std::filesystem::current_path(cwd_ec);
            if (cwd_ec || root_path.empty()) {
                g_state.store(VISE_CORE_FAILED, std::memory_order_release);
                return 0;
            }
        }

        if (!root_path.is_absolute()) {
            std::error_code abs_ec;
            const auto abs_root = std::filesystem::absolute(root_path, abs_ec);
            if (!abs_ec && !abs_root.empty())
                root_path = abs_root;
        }

        std::error_code dir_ec;
        if (!std::filesystem::is_directory(root_path, dir_ec) || dir_ec) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        if (!open_log(root_path / "vise.log")) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        const char* skip_tls = std::getenv("VISE_LINUX_SKIP_TLS_CHECK");
        const bool skip_tls_enabled = (skip_tls != nullptr && std::string_view(skip_tls) == "1");
        g_skip_tls_check.store(skip_tls_enabled, std::memory_order_relaxed);
        if (skip_tls_enabled)
            log(VISE_LOG_WARN, "VISE_LINUX_SKIP_TLS_CHECK=1 active; bypassing GS/TEB TLS probe");

        log(VISE_LOG_INFO, "libvise_core.so bootstrap started; root=" + path_to_utf8(root_path));

        const auto config_result = vise::core::load_core_config_file(root_path / "vise.ini");
        vise::core::CoreConfig config{};
        if (config_result.ok) {
            config = config_result.config;
            if (config_result.file_found) {
                log(VISE_LOG_INFO,
                    "loaded config from 'vise.ini': " + format_config_summary(config));
            } else {
                log(VISE_LOG_INFO,
                    "vise.ini not found; using defaults: " + format_config_summary(config));
            }
        } else {
            config = config_result.config; // every line that did parse; defaults for the rest
            log(VISE_LOG_WARN,
                "problem in 'vise.ini' (" + config_result.error +
                    "); using: " + format_config_summary(config));
        }
        min_log_level_.store(static_cast<int32_t>(config.min_log_level),
                             std::memory_order_relaxed);

        auto loaded = load_profiles_and_maps(root_path / utf8_to_path(config.profiles_dir));

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_reloadable_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_state.store(VISE_CORE_WAITING_FOR_IMAGE, std::memory_order_release);

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = false;
            plugin_reload_requests_.clear();
        }

        try {
            worker_ = std::thread(&LinuxCoreRuntime::worker_main,
                                  this,
                                  root_path,
                                  config,
                                  std::move(loaded.profiles),
                                  std::move(loaded.native_maps));
        } catch (...) {
            log(VISE_LOG_ERROR, "failed to spawn libvise_core.so worker thread");
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            close_log();
            return 0;
        }

        active_ = true;
        return 1;
    }

    int request_plugin_reload(const char* name_or_path)
    {
        auto path = name_or_path ? utf8_to_path(name_or_path) : std::filesystem::path{};
        {
            std::lock_guard lock(wait_mutex_);
            if (stop_requested_ || g_state.load(std::memory_order_acquire) != VISE_CORE_ACTIVE)
                return 0;
            if (std::find(plugin_reload_requests_.begin(), plugin_reload_requests_.end(), path) !=
                plugin_reload_requests_.end()) {
                return 1;
            }
            if (plugin_reload_requests_.size() >= 32u)
                return 0;
            plugin_reload_requests_.push_back(std::move(path));
        }
        wait_cv_.notify_all();
        return 1;
    }

    void shutdown()
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!active_) {
            g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
            return;
        }

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = true;
        }
        wait_cv_.notify_all();

        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_reloadable_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_skip_tls_check.store(false, std::memory_order_relaxed);
        g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
        active_ = false;

        log(VISE_LOG_INFO, "libvise_core.so shutdown complete");
        close_log();
    }

    void log_error(std::string_view message) noexcept
    {
        try {
            log(VISE_LOG_ERROR, message);
        } catch (...) {
        }
    }

private:
    struct ProfileCatalog {
        std::vector<vise::core::Profile> profiles;
        std::vector<vise::core::NativeMapParseResult> native_maps;
    };

    bool open_log(const std::filesystem::path& path)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open())
            log_stream_.close();
        log_stream_.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
        return log_stream_.is_open();
    }

    void close_log()
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open()) {
            log_stream_.flush();
            log_stream_.close();
        }
    }

    void log(vise_log_level_t level, std::string_view message)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (!log_stream_.is_open())
            return;

        const std::string_view label = log_level_label(level);
        log_stream_.write("[", 1);
        log_stream_.write(label.data(), static_cast<std::streamsize>(label.size()));
        log_stream_.write("] ", 2);
        if (!message.empty())
            log_stream_.write(message.data(), static_cast<std::streamsize>(message.size()));
        log_stream_.write("\n", 1);
        log_stream_.flush();
    }

    static void plugin_log_sink(void* context,
                                vise_log_level_t level,
                                vise_str_view_t message) noexcept
    {
        if (!context)
            return;
        try {
            auto* self = static_cast<LinuxCoreRuntime*>(context);
            const int32_t threshold = self->min_log_level_.load(std::memory_order_relaxed);
            if (static_cast<int32_t>(level) < threshold)
                return;
            std::string_view view;
            if (message.data != nullptr && message.len > 0u)
                view = std::string_view(message.data, message.len);
            self->log(level, view);
        } catch (...) {
        }
    }

    ProfileCatalog load_profiles_and_maps(const std::filesystem::path& profiles_dir)
    {
        ProfileCatalog catalog{};

        auto dir_result = vise::core::load_profiles_from_directory(profiles_dir);
        if (!dir_result.directory_available) {
            log(VISE_LOG_WARN,
                "profiles directory unavailable: '" + path_to_utf8(profiles_dir) + "'");
            return catalog;
        }

        if (min_log_level_.load(std::memory_order_relaxed) <= static_cast<int32_t>(VISE_LOG_DEBUG)) {
            for (const auto& schema_path : dir_result.skipped_schema_paths) {
                log(VISE_LOG_DEBUG,
                    "skipped JSON schema file '" + path_to_utf8(schema_path.filename()) + "'");
            }
        }

        std::size_t native_map_files_loaded = 0u;
        std::size_t native_map_entries_loaded = 0u;

        for (const auto& map_path : dir_result.native_map_paths) {
            const std::string filename = path_to_utf8(map_path.filename());
            std::string raw_json;
            std::string io_error;
            if (!read_text_file_bounded(
                    map_path, 16u * 1024u * 1024u, raw_json, io_error)) {
                log(VISE_LOG_WARN,
                    "failed to load native map '" + filename + "': " + io_error);
                continue;
            }

            auto map_result = vise::core::parse_native_map_json(raw_json);
            if (map_result.error == vise::core::NativeMapError::none) {
                ++native_map_files_loaded;
                native_map_entries_loaded += map_result.entries.size();
                std::string details = "loaded native map";
                if (!map_result.build.empty())
                    details += " build='" + map_result.build + "'";
                details += " entries=" + std::to_string(map_result.entries.size()) +
                           " from '" + filename + "'";
                log(VISE_LOG_INFO, details);
                catalog.native_maps.push_back(std::move(map_result));
            } else {
                log(VISE_LOG_WARN,
                    "failed to parse native map '" + filename + "': " + map_result.message);
            }
        }

        for (auto& entry : dir_result.profiles) {
            const std::string filename = path_to_utf8(entry.path.filename());
            log(VISE_LOG_INFO,
                "loaded profile build='" + entry.profile.build +
                    "' executable='" + entry.profile.executable +
                    "' image_size=" + std::to_string(entry.profile.pe_image_size) +
                    " coff_timestamp=" + format_hex_u32(entry.profile.coff_timestamp) +
                    " from '" + filename + "'");
            catalog.profiles.push_back(std::move(entry.profile));
        }

        for (const auto& failure : dir_result.failures) {
            const std::string filename = path_to_utf8(failure.path.filename());
            log(VISE_LOG_WARN,
                "failed to load profile '" + filename + "': " + failure.message);
        }

        if (native_map_files_loaded > 0u) {
            log(VISE_LOG_INFO,
                "native map catalog load complete: files=" +
                    std::to_string(native_map_files_loaded) +
                    ", entries=" + std::to_string(native_map_entries_loaded));
        }

        if (catalog.profiles.empty()) {
            log(VISE_LOG_WARN,
                "no valid profiles loaded from '" + path_to_utf8(profiles_dir) + "'");
        }

        return catalog;
    }

    void worker_main(std::filesystem::path root_path,
                     vise::core::CoreConfig config,
                     std::vector<vise::core::Profile> profiles,
                     std::vector<vise::core::NativeMapParseResult> native_maps)
    {
        vise::linux_preload::LinuxInlineHook script_hook{};
        bool using_script_thread_hook = false;
        const auto deactivate_script_hook = [&]() noexcept {
            g_script_bridge.active.store(false, std::memory_order_release);
            const auto drain_deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (g_script_bridge.in_detour.load(std::memory_order_acquire) != 0u &&
                   std::chrono::steady_clock::now() < drain_deadline) {
                std::this_thread::yield();
            }
            if (using_script_thread_hook) {
                (void)script_hook.uninstall();
                using_script_thread_hook = false;
            }
            {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                g_script_bridge.core.store(nullptr, std::memory_order_release);
            }
            g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
        };

        try {
            std::optional<vise::core::MappedImageMatch> match;
            const vise::core::Profile* matched_profile = nullptr;
            const auto poll_interval = std::chrono::milliseconds(config.poll_interval_ms);

            while (true) {
                for (const auto& profile : profiles) {
                    auto candidate =
                        vise::linux_preload::find_live_mapped_pe_for_profile(profile);
                    if (candidate.has_value()) {
                        match = std::move(candidate);
                        matched_profile = &profile;
                        break;
                    }
                }

                if (match.has_value())
                    break;

                std::unique_lock<std::mutex> lock(wait_mutex_);
                if (wait_cv_.wait_for(lock, poll_interval,
                                      [this]() { return stop_requested_; })) {
                    log(VISE_LOG_INFO, "shutdown requested before target image match");
                    return;
                }
            }

            const auto matched_base = static_cast<uint64_t>(match->base_address);
            log(VISE_LOG_INFO,
                "matched target image via /proc/self/maps: build='" + matched_profile->build +
                    "' executable='" + matched_profile->executable +
                    "' base=" + format_hex_u64(matched_base) +
                    " image_size=" + std::to_string(match->identity.image_size) +
                    " coff_timestamp=" + format_hex_u32(match->identity.coff_timestamp));

            vise::core::NativeRegistry native_registry{};
            std::unordered_map<uint64_t, std::string_view> known_native_names;
            std::size_t named_natives = 0u;
            std::size_t unverified_natives = 0u;

            for (const auto& map : native_maps) {
                if (!map.build.empty() && map.build != matched_profile->build)
                    continue;
                for (const auto& entry : map.entries) {
                    if (entry.hash == 0u)
                        continue;
                    if (!entry.name.empty())
                        known_native_names.emplace(entry.hash, std::string_view(entry.name));
                    if (!entry.rva.has_value())
                        continue;
                    if (*entry.rva >= match->identity.image_size) {
                        ++unverified_natives;
                        continue;
                    }
                    const uint64_t handler_addr = matched_base + *entry.rva;
                    if (!verify_live_gta6_native_handler(handler_addr,
                                                         matched_base,
                                                         match->identity.image_size,
                                                         entry.hash)) {
                        ++unverified_natives;
                        continue;
                    }
                    void* handler_ptr =
                        reinterpret_cast<void*>(static_cast<std::uintptr_t>(handler_addr));
                    if (native_registry.register_native(
                            entry.hash, &live_gta6_native_trampoline, handler_ptr, entry.name) ==
                        VISE_OK) {
                        if (!entry.name.empty())
                            ++named_natives;
                    }
                }
            }
            if (named_natives > 0u || unverified_natives > 0u) {
                log(VISE_LOG_INFO,
                    "live native handler verification: verified=" +
                        std::to_string(named_natives) +
                        ", skipped=" + std::to_string(unverified_natives));
            }

            const auto pdata_discovered =
                discover_live_pdata_natives(matched_base, match->identity.image_size);
            for (const auto& item : pdata_discovered) {
                if (native_registry.contains(item.hash))
                    continue;
                std::string_view canonical_name{};
                if (const auto it = known_native_names.find(item.hash);
                    it != known_native_names.end()) {
                    canonical_name = it->second;
                }
                if (native_registry.register_native(
                        item.hash, &live_gta6_native_trampoline, item.handler_addr,
                        canonical_name) == VISE_OK) {
                    if (!canonical_name.empty())
                        ++named_natives;
                }
            }

            log(VISE_LOG_INFO,
                "live native discovery complete: named=" + std::to_string(named_natives) +
                    ", pdata_total=" + std::to_string(pdata_discovered.size()) +
                    ", total_registered=" + std::to_string(native_registry.count()));

            vise::offline::Core core(&LinuxCoreRuntime::plugin_log_sink, this, false);
            if (native_registry.count() > 0u) {
                core.set_native_registry(&native_registry);
                log(VISE_LOG_INFO,
                    "native registry attached to core (count=" +
                        std::to_string(native_registry.count()) + ")");
            }

            vise::offline::PluginManager manager(core, {
                .watch = config.enable_plugin_watch,
                .extension = u8".so",
                .dispatch_mutex = &g_core_dispatch_mutex,
            });
            const std::filesystem::path plugins_dir =
                root_path / utf8_to_path(config.plugins_dir);
            std::error_code plugins_ec;
            if (!std::filesystem::is_directory(plugins_dir, plugins_ec) || plugins_ec) {
                log(VISE_LOG_WARN,
                    "plugins directory unavailable: '" + path_to_utf8(plugins_dir) + "'");
            }

            const std::filesystem::path packages_dir =
                root_path / utf8_to_path(vise::mod_package::packages_directory_name);
            const auto package_scan = vise::mod_package::scan_packages(packages_dir);
            if (!package_scan.root_error.empty())
                log(VISE_LOG_WARN, package_scan.root_error);
            for (const auto& link : package_scan.skipped_links) {
                log(VISE_LOG_WARN,
                    "package path skipped (symbolic link or reparse point): '" +
                        path_to_utf8(link) + "'");
            }
            for (const auto& invalid : package_scan.invalid) {
                log(VISE_LOG_WARN, "package '" + invalid.id + "' skipped: " + invalid.error);
            }
            if (!package_scan.active.empty() || !package_scan.disabled.empty() ||
                !package_scan.invalid.empty()) {
                log(VISE_LOG_INFO,
                    "package scan: active=" + std::to_string(package_scan.active.size()) +
                        ", disabled=" + std::to_string(package_scan.disabled.size()) +
                        ", invalid=" + std::to_string(package_scan.invalid.size()));
            }

            std::vector<vise::offline::PluginManager::ExcludedPlugin> package_exclusions;
            for (const auto& declared :
                 vise::mod_package::declared_package_plugins(package_scan)) {
                const auto exists = std::find_if(
                    package_exclusions.begin(), package_exclusions.end(),
                    [&declared](const vise::offline::PluginManager::ExcludedPlugin& item) {
                        return vise::mod_package::same_plugin_filename(item.filename,
                                                                       declared.filename);
                    });
                if (exists == package_exclusions.end()) {
                    package_exclusions.push_back(
                        {declared.filename,
                         "package '" + declared.package_id + "' provides this plugin"});
                }
            }

            const auto report = manager.load_directory(plugins_dir, package_exclusions);
            for (const auto& plugin_name : manager.loaded_names())
                log(VISE_LOG_INFO, "loaded plugin '" + plugin_name + "'");
            for (const auto& plain_name : report.plain) {
                log(VISE_LOG_INFO,
                    "loaded plain plugin '" + plain_name +
                        "' (no vise_plugin_init, so VISE keeps it loaded but does not call it)");
            }
            for (const auto& failure : report.failures)
                log(VISE_LOG_ERROR, failure.message);
            for (const auto& excluded : report.excluded) {
                log(VISE_LOG_INFO,
                    "flat plugin '" + excluded.filename + "' not loaded: " + excluded.reason);
            }
            log(VISE_LOG_INFO,
                "plugin directory load complete: loaded=" + std::to_string(report.loaded) +
                    ", failed=" + std::to_string(report.failures.size()) +
                    ", plain=" + std::to_string(report.plain.size()));

            const auto package_report = manager.load_package_plugins(package_scan, root_path);
            for (const auto& plugin_name : package_report.plain) {
                log(VISE_LOG_INFO,
                    "loaded plain package plugin '" + plugin_name +
                        "' (no vise_plugin_init, so VISE keeps it loaded but does not call it)");
            }
            for (const auto& rejected : package_report.rejected)
                log(VISE_LOG_WARN, rejected.message);
            for (const auto& failure : package_report.failures)
                log(VISE_LOG_ERROR, failure.message);
            if (!package_scan.active.empty()) {
                log(VISE_LOG_INFO,
                    "package plugin load complete: loaded=" +
                        std::to_string(package_report.loaded) + ", failed=" +
                        std::to_string(package_report.failures.size()) + ", plain=" +
                        std::to_string(package_report.plain.size()) + ", packages=" +
                        std::to_string(package_scan.active.size()));
            }

            if (config.enable_luau_watch) {
                const auto watch_dir =
                    manager.find_loaded_symbol<vise_luau_watch_directory_fn>(
                        "vise_luau_watch_directory", "libvise-luau.so");
                if (watch_dir != nullptr) {
                    std::filesystem::path scripts_dir =
                        root_path / utf8_to_path(config.scripts_dir);
                    if (!scripts_dir.is_absolute()) {
                        std::error_code abs_ec;
                        const auto abs_scripts = std::filesystem::absolute(scripts_dir, abs_ec);
                        if (!abs_ec && !abs_scripts.empty())
                            scripts_dir = abs_scripts;
                    }

                    std::error_code scripts_ec;
                    if (std::filesystem::is_directory(scripts_dir, scripts_ec) && !scripts_ec) {
                        const std::string utf8_scripts_dir = path_to_utf8(scripts_dir);
                        const vise_status_t watch_status = watch_dir(vise::view(utf8_scripts_dir));
                        if (watch_status == VISE_OK) {
                            g_luau_watch_active.store(1u, std::memory_order_relaxed);
                            log(VISE_LOG_INFO,
                                "luau directory watch active: '" + utf8_scripts_dir + "'");
                        } else {
                            log(VISE_LOG_WARN,
                                "vise_luau_watch_directory failed for '" + utf8_scripts_dir +
                                    "' (status=" + std::string(vise_status_name(watch_status)) +
                                    ")");
                        }
                    } else {
                        log(VISE_LOG_INFO,
                            "luau directory watch skipped; directory unavailable: '" +
                                path_to_utf8(scripts_dir) + "'");
                    }
                }
            }

            const auto publish_plugin_counts = [](vise::offline::PluginManager::Counts counts) {
                g_loaded_plugins.store(static_cast<uint32_t>(counts.loaded), std::memory_order_relaxed);
                g_failed_plugins.store(static_cast<uint32_t>(counts.failed), std::memory_order_relaxed);
                g_reloadable_plugins.store(static_cast<uint32_t>(counts.reloadable),
                                           std::memory_order_relaxed);
            };
            publish_plugin_counts(manager.counts());
            g_matched_image_base.store(matched_base, std::memory_order_relaxed);
            g_tick_count.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_ACTIVE, std::memory_order_release);

            const uint32_t safe_tick_hz = std::max<uint32_t>(config.tick_hz, 1u);
            const auto tick_interval =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(1.0 / static_cast<double>(safe_tick_hz)));

            if (matched_profile->script_tick.has_value() &&
                matched_profile->script_tick->rva < match->identity.image_size) {
                const auto& hook_cfg = *matched_profile->script_tick;
                void* target_addr = reinterpret_cast<void*>(
                    static_cast<std::uintptr_t>(matched_base + hook_cfg.rva));
                std::string hook_error;

                g_script_bridge.active.store(false, std::memory_order_relaxed);
                g_script_bridge.core.store(&core, std::memory_order_release);
                g_script_bridge.tick_interval = tick_interval;
                g_script_bridge.total_ticks.store(0u, std::memory_order_relaxed);
                g_script_bridge.initialized_clock = false;
                g_script_bridge.every_frame =
                    (config.game_tick == vise::core::GameTick::frame);
                g_script_bridge.frame_tick = {};
                g_script_bridge.original_interp.store(nullptr, std::memory_order_release);

                if (script_hook.install(target_addr,
                                        script_interp_to_ptr(&script_tick_detour),
                                        hook_cfg.prologue,
                                        hook_cfg.patch_len,
                                        &hook_error,
                                        &g_script_bridge.original_interp)) {
                    g_script_bridge.active.store(true, std::memory_order_release);
                    using_script_thread_hook = true;
                    log(VISE_LOG_INFO,
                        "script-thread inline hook installed at " +
                            format_hex_u64(matched_base + hook_cfg.rva) +
                            " (rva=" + format_hex_u32(hook_cfg.rva) +
                            ", patch_len=" + std::to_string(hook_cfg.patch_len) +
                            ", near_relay=" +
                            std::string(script_hook.used_near_relay() ? "true" : "false") + ")");
                } else {
                    g_script_bridge.core.store(nullptr, std::memory_order_release);
                    g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
                    log(VISE_LOG_WARN,
                        "script-thread inline hook skipped (" + hook_error +
                            "); using worker tick loop");
                }
            }

            auto total_ticks = vise::offline::run_plugin_worker(
                manager, {wait_mutex_, wait_cv_, stop_requested_, plugin_reload_requests_},
                config.enable_plugin_watch, !using_script_thread_hook, tick_interval,
                [&core](double dt_seconds, uint64_t ticks) {
                    std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                    (void)core.dispatch(dt_seconds);
                    g_tick_count.store(ticks, std::memory_order_relaxed);
                },
                publish_plugin_counts);
            if (using_script_thread_hook) {
                deactivate_script_hook();
                total_ticks = g_script_bridge.total_ticks.load(std::memory_order_relaxed);
                log(VISE_LOG_INFO, "script-thread inline hook uninstalled");
            }

            core.set_native_registry(nullptr);
            log(VISE_LOG_INFO, "tick loop stopped; total_ticks=" + std::to_string(total_ticks));
            log(VISE_LOG_INFO, "unloading plugins");
            manager.unload_all();
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            log(VISE_LOG_INFO, "libvise_core.so worker stopped");
        } catch (...) {
            deactivate_script_hook();
            log(VISE_LOG_ERROR, "unexpected exception in libvise_core.so worker thread");
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
        }
    }

    std::mutex lifecycle_mutex_;
    std::mutex log_mutex_;
    std::ofstream log_stream_;
    std::atomic<int32_t> min_log_level_{static_cast<int32_t>(VISE_LOG_INFO)};
    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    bool active_ = false;
    bool stop_requested_ = false;
    std::vector<std::filesystem::path> plugin_reload_requests_;
    std::thread worker_;
};

LinuxCoreRuntime& runtime()
{
    static LinuxCoreRuntime* instance = new LinuxCoreRuntime();
    return *instance;
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept
{
    try {
        std::string message(prefix);
        if (target != nullptr) {
            message += " (handler=";
            message += format_hex_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(target)));
            message += ")";
        }
        message += ": ";
        message += vise::core::format_fault_report(report);
        runtime().log_error(message);
    } catch (...) {
    }
}

#if defined(__linux__)
using UnshareFn = int (*)(int);
using PthreadCreateFn = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);

std::atomic<UnshareFn> g_real_unshare{nullptr};
std::atomic<PthreadCreateFn> g_real_pthread_create{nullptr};
std::atomic<bool> g_passthrough_after_fork{false};
std::atomic<bool> g_reported_resolve_failure{false};

// >0 while the dynamic linker is still inside our constructor. dlopen from
// there deadlocks on the loader lock. >0 also while we are resolving, so a
// nested pthread_create cannot re-enter dlopen.
thread_local int g_loader_depth = 0;
thread_local int g_resolving = 0;
thread_local int g_block_worker = 0;

template <typename Fn>
Fn fn_from_raw(void* raw) noexcept
{
    Fn fn = nullptr;
    if (raw == nullptr)
        return nullptr;
    static_assert(sizeof(fn) == sizeof(raw), "function pointer must match void*");
    std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

// Identify this DSO's load base via a local static object (object pointer,
// never a function-to-object cast, and immune to GOT symbol preemption).
// Under dlopen(RTLD_LOCAL), &pthread_create inside this DSO can resolve via
// GOT to libc's pthread_create, which would falsely match dlsym(libc, ...)
// if we compared pointer bytes against &pthread_create. Comparing dladdr
// dli_fbase against our own DSO base rejects only our own interposers.
void* self_dso_base() noexcept
{
    static const char kSelfAnchor = 0;
    Dl_info info{};
    if (::dladdr(&kSelfAnchor, &info) != 0)
        return info.dli_fbase;
    return nullptr;
}

template <typename Fn, typename Self>
Fn reject_self(Fn fn, Self self) noexcept
{
    if (fn == nullptr)
        return nullptr;
    if (void* const self_base = self_dso_base(); self_base != nullptr) {
        Dl_info cand_info{};
        if (::dladdr(fn_to_ptr(fn), &cand_info) != 0 && cand_info.dli_fbase != nullptr) {
            if (cand_info.dli_fbase == self_base)
                return nullptr;
            return fn;
        }
    }
    static_assert(sizeof(Fn) == sizeof(Self), "function pointer size mismatch");
    unsigned char fn_bytes[sizeof(Fn)] = {};
    unsigned char self_bytes[sizeof(Self)] = {};
    std::memcpy(fn_bytes, &fn, sizeof(fn_bytes));
    std::memcpy(self_bytes, &self, sizeof(self_bytes));
    if (std::memcmp(fn_bytes, self_bytes, sizeof(fn_bytes)) == 0)
        return nullptr;
    return fn;
}

// RTLD_NEXT is correct while we are earlier than libc (LD_PRELOAD). It is
// NULL when this DSO was dlopen'd after libc. RTLD_DEFAULT is not a fallback:
// from inside unshare/pthread_create it returns our own symbol.
template <typename Fn>
Fn lookup_next(const char* name, Fn self) noexcept
{
    dlerror();
    return reject_self(fn_from_raw<Fn>(dlsym(RTLD_NEXT, name)), self);
}

void* noload_symbol(const char* so_name, const char* symbol) noexcept
{
    if (so_name == nullptr || so_name[0] == '\0' || symbol == nullptr)
        return nullptr;
    // RTLD_NOLOAD only bumps a library that is already mapped. Loading a
    // second libc is not a fallback.
    void* handle = ::dlopen(so_name, RTLD_LAZY | RTLD_NOLOAD);
    if (handle == nullptr)
        return nullptr;
    dlerror();
    return ::dlsym(handle, symbol);
}

void note_loaded_runtimes(ViseLinuxRuntimeLibs& libs) noexcept
{
    libs = ViseLinuxRuntimeLibs{};
    ::dl_iterate_phdr(&vise_linux_note_runtime_lib, &libs);
}

template <typename Fn>
Fn first_noload(const char* const* names, Fn self, const char* symbol) noexcept
{
    if (names == nullptr)
        return nullptr;
    for (std::size_t i = 0; names[i] != nullptr; ++i) {
        if (Fn fn = reject_self(fn_from_raw<Fn>(noload_symbol(names[i], symbol)), self))
            return fn;
    }
    return nullptr;
}

int unshare_via_syscall(int flags) noexcept
{
#if defined(SYS_unshare)
    return static_cast<int>(::syscall(SYS_unshare, flags));
#else
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

PthreadCreateFn resolve_pthread_from_modules() noexcept
{
    // Prefer the sanitizer interceptor when this DSO was loaded after it.
    // Calling libc pthread_create directly skips ASan's thread start wrapper
    // and the worker then faults in instrumented code. The interceptor's
    // RTLD_NEXT does not see us when we were opened RTLD_LOCAL.
    static const char* const asan_names[] = {
        "libasan.so.8",
        "libasan.so.6",
        "libasan.so.5",
        "libasan.so",
        "libclang_rt.asan-x86_64.so",
        "libclang_rt.asan-aarch64.so",
        "libclang_rt.asan-i386.so",
        nullptr,
    };
    if (PthreadCreateFn fn = first_noload<PthreadCreateFn>(asan_names, &pthread_create, "pthread_create"))
        return fn;

    static const char* const libc_names[] = {
        "libpthread.so.0",
        "libc.so.6",
        "libc.musl-x86_64.so.1",
        "libc.musl-aarch64.so.1",
        "libc.musl-i386.so.1",
        "libc.musl-arm.so.1",
        "libc.musl-armhf.so.1",
        "libc.musl-riscv64.so.1",
        "libc.musl-powerpc64.so.1",
        nullptr,
    };
    if (PthreadCreateFn fn = first_noload<PthreadCreateFn>(libc_names, &pthread_create, "pthread_create"))
        return fn;

    ViseLinuxRuntimeLibs libs{};
    note_loaded_runtimes(libs);
    const char* paths[] = {libs.asan, libs.pthread, libs.libc, nullptr};
    if (PthreadCreateFn fn = first_noload<PthreadCreateFn>(paths, &pthread_create, "pthread_create"))
        return fn;

    Dl_info info{};
    if (::dladdr(fn_to_ptr(::getpid), &info) != 0 && info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        if (PthreadCreateFn fn = reject_self(
                fn_from_raw<PthreadCreateFn>(noload_symbol(info.dli_fname, "pthread_create")),
                &pthread_create)) {
            return fn;
        }
    }
    // Under dlopen(RTLD_LOCAL), our interposer is not in the global scope, so
    // RTLD_DEFAULT resolves directly to libc/sanitizer; reject_self still
    // guards against recursion via dli_fbase != self_dso_base().
    dlerror();
    if (PthreadCreateFn fn = reject_self(
            fn_from_raw<PthreadCreateFn>(::dlsym(RTLD_DEFAULT, "pthread_create")),
            &pthread_create)) {
        return fn;
    }
    return nullptr;
}

UnshareFn resolve_unshare_from_modules() noexcept
{
    static const char* const libc_names[] = {
        "libc.so.6",
        "libc.musl-x86_64.so.1",
        "libc.musl-aarch64.so.1",
        "libc.musl-i386.so.1",
        "libc.musl-arm.so.1",
        "libc.musl-armhf.so.1",
        "libc.musl-riscv64.so.1",
        "libc.musl-powerpc64.so.1",
        nullptr,
    };
    if (UnshareFn fn = first_noload<UnshareFn>(libc_names, &unshare, "unshare"))
        return fn;

    ViseLinuxRuntimeLibs libs{};
    note_loaded_runtimes(libs);
    if (libs.libc[0] != '\0') {
        if (UnshareFn fn = reject_self(fn_from_raw<UnshareFn>(noload_symbol(libs.libc, "unshare")), &unshare))
            return fn;
    }
    Dl_info info{};
    if (::dladdr(fn_to_ptr(::getpid), &info) != 0 && info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        if (UnshareFn fn = reject_self(fn_from_raw<UnshareFn>(noload_symbol(info.dli_fname, "unshare")), &unshare))
            return fn;
    }
    return nullptr;
}

void cache_libc_interpose_targets(bool allow_module_lookup) noexcept
{
    if (g_resolving != 0)
        return;
    ++g_resolving;
    struct ResolvingGuard {
        ~ResolvingGuard()
        {
            if (g_resolving > 0)
                --g_resolving;
        }
    } resolving_guard;

    if (g_real_unshare.load(std::memory_order_relaxed) == nullptr) {
        if (UnshareFn fn = lookup_next<UnshareFn>("unshare", &unshare))
            g_real_unshare.store(fn, std::memory_order_release);
    }
    if (g_real_pthread_create.load(std::memory_order_relaxed) == nullptr) {
        if (PthreadCreateFn fn = lookup_next<PthreadCreateFn>("pthread_create", &pthread_create))
            g_real_pthread_create.store(fn, std::memory_order_release);
    }

    // Module lookup takes the loader lock. Skip it while our constructor is
    // still on that lock, and never recurse if dlopen calls pthread_create.
    if (allow_module_lookup && g_loader_depth == 0) {
        if (g_real_pthread_create.load(std::memory_order_relaxed) == nullptr) {
            if (PthreadCreateFn fn = resolve_pthread_from_modules())
                g_real_pthread_create.store(fn, std::memory_order_release);
        }
        if (g_real_unshare.load(std::memory_order_relaxed) == nullptr) {
            if (UnshareFn fn = resolve_unshare_from_modules())
                g_real_unshare.store(fn, std::memory_order_release);
        }
    }

    // syscall(SYS_unshare) does not recurse into our interposer. It is the
    // last resort when RTLD_NEXT is NULL (dlopen) on both glibc and musl.
    if (g_real_unshare.load(std::memory_order_relaxed) == nullptr)
        g_real_unshare.store(&unshare_via_syscall, std::memory_order_release);

    (void)resolving_guard;
}

// Basenames copied into caller-owned buffers. string_view into those buffers
// is only formed after the struct is in its final stack slot (a returned
// self-referential view would dangle).
struct ProcessNames {
    char comm[256]{};
    char exe[4096]{};
    char argv0[4096]{};
    char invoke_short[256]{};
    char invoke_full[4096]{};
    std::size_t comm_len = 0;
    std::size_t exe_len = 0;
    std::size_t argv0_len = 0;
    std::size_t invoke_short_len = 0;
    std::size_t invoke_full_len = 0;
};

void store_basename(char* dest, std::size_t dest_size, std::size_t& out_len, std::string_view text) noexcept
{
    out_len = 0;
    if (dest == nullptr || dest_size == 0)
        return;
    dest[0] = '\0';
    while (!text.empty() && (text.back() == '\0' || text.back() == '\n' || text.back() == '\r'))
        text.remove_suffix(1);
    if (text.empty())
        return;
    const std::string_view base = vise::linux_preload::path_basename(text);
    std::size_t n = base.size();
    if (n >= dest_size)
        n = dest_size - 1u;
    if (n > 0u)
        std::memcpy(dest, base.data(), n);
    dest[n] = '\0';
    out_len = n;
}

void read_proc_basename(const char* path, bool cmdline_argv0, char* dest, std::size_t dest_size, std::size_t& out_len) noexcept
{
    out_len = 0;
    if (dest == nullptr || dest_size == 0)
        return;
    dest[0] = '\0';
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    char buf[4096];
    const ssize_t nread = ::read(fd, buf, sizeof(buf));
    ::close(fd);
    if (nread <= 0)
        return;
    std::size_t len = static_cast<std::size_t>(nread);
    if (cmdline_argv0) {
        std::size_t i = 0u;
        while (i < len && buf[i] != '\0')
            ++i;
        len = i;
    }
    store_basename(dest, dest_size, out_len, std::string_view(buf, len));
}

ProcessNames current_process_names() noexcept
{
    ProcessNames names{};
    read_proc_basename("/proc/self/comm", false, names.comm, sizeof(names.comm), names.comm_len);
    read_proc_basename("/proc/self/cmdline", true, names.argv0, sizeof(names.argv0), names.argv0_len);
    char exe_path[4096];
    const ssize_t nread = ::readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1u);
    if (nread > 0) {
        exe_path[static_cast<std::size_t>(nread)] = '\0';
        store_basename(names.exe, sizeof(names.exe), names.exe_len,
                       std::string_view(exe_path, static_cast<std::size_t>(nread)));
    }
    if (program_invocation_short_name != nullptr && program_invocation_short_name[0] != '\0') {
        store_basename(names.invoke_short, sizeof(names.invoke_short), names.invoke_short_len,
                       std::string_view(program_invocation_short_name));
    }
    if (program_invocation_name != nullptr && program_invocation_name[0] != '\0') {
        store_basename(names.invoke_full, sizeof(names.invoke_full), names.invoke_full_len,
                       std::string_view(program_invocation_name));
    }
    return names;
}

std::string_view name_at(const char* buf, std::size_t len) noexcept
{
    return std::string_view(buf, len);
}

bool any_name_has_pengvin(const ProcessNames& names) noexcept
{
    const std::string_view views[] = {
        name_at(names.comm, names.comm_len),
        name_at(names.exe, names.exe_len),
        name_at(names.argv0, names.argv0_len),
        name_at(names.invoke_short, names.invoke_short_len),
        name_at(names.invoke_full, names.invoke_full_len),
    };
    for (const std::string_view name : views) {
        if (vise::linux_preload::name_has_pengvin(name))
            return true;
    }
    return false;
}

bool any_name_is_helper(const ProcessNames& names) noexcept
{
    const std::string_view views[] = {
        name_at(names.comm, names.comm_len),
        name_at(names.exe, names.exe_len),
        name_at(names.argv0, names.argv0_len),
        name_at(names.invoke_short, names.invoke_short_len),
        name_at(names.invoke_full, names.invoke_full_len),
    };
    for (const std::string_view name : views) {
        if (vise::linux_preload::name_is_preload_helper(name))
            return true;
    }
    return false;
}

// VISE_LINUX_TARGET_COMM is a comma-separated basename allow-list. Unset
// means every non-helper process may attach. A set list keeps inherited
// LD_PRELOAD dormant in bwrap, sh, and the launcher GUI.
bool target_comm_rejects(const ProcessNames& names) noexcept
{
    const char* filter = std::getenv("VISE_LINUX_TARGET_COMM");
    if (filter == nullptr || filter[0] == '\0')
        return false;
    const std::string_view list(filter);
    const std::string_view views[] = {
        name_at(names.comm, names.comm_len),
        name_at(names.exe, names.exe_len),
        name_at(names.argv0, names.argv0_len),
        name_at(names.invoke_short, names.invoke_short_len),
        name_at(names.invoke_full, names.invoke_full_len),
    };
    for (const std::string_view name : views) {
        if (!name.empty() && vise::linux_preload::comm_list_allows(list, name))
            return false;
    }
    return true;
}

void ensure_worker_started() noexcept
{
    if (g_block_worker != 0 || g_resolving != 0)
        return;
    if (g_passthrough_after_fork.load(std::memory_order_relaxed))
        return;
    if (!g_worker_gate.try_claim())
        return;
    try {
        (void)runtime().bootstrap({});
    } catch (...) {
    }
}

#endif

__attribute__((constructor, used)) void vise_linux_preload_init()
{
#if defined(__linux__)
    // No other .init in this DSO starts a thread. offline_core and the Luau
    // host headers only spawn from explicit calls, and libvise-luau.so is
    // dlopen'd by the worker after unshare returns. The constructor itself
    // stays single-threaded unless VISE_LINUX_EAGER_* is set on a non-helper.
    struct LoaderDepth {
        LoaderDepth() noexcept
        {
            ++g_loader_depth;
        }
        ~LoaderDepth()
        {
            if (g_loader_depth > 0)
                --g_loader_depth;
        }
    } loader_depth;

    // RTLD_NEXT only. dlopen here would deadlock inside the loader lock.
    // A host that dlopen'd us resolves libc later, from bootstrap.
    cache_libc_interpose_targets(false);

    using vise::linux_preload::PreloadBoot;
    using vise::linux_preload::PreloadBootInput;
    using vise::linux_preload::decide_preload_boot;
    using vise::linux_preload::env_flag_one;

    const ProcessNames names = current_process_names();
    const PreloadBootInput boot{
        env_flag_one(std::getenv("VISE_LINUX_DISABLE")),
        env_flag_one(std::getenv("VISE_LINUX_EAGER_INIT")),
        env_flag_one(std::getenv("VISE_LINUX_EAGER_WORKER")),
        env_flag_one(std::getenv("VISE_LINUX_DEFER_WORKER")),
        env_flag_one(std::getenv("VISE_LINUX_DEFER_UNSHARE")),
        any_name_has_pengvin(names),
        any_name_is_helper(names),
        target_comm_rejects(names),
    };
    const PreloadBoot mode = decide_preload_boot(boot);
    ++g_block_worker;
    (void)::pthread_atfork(nullptr, nullptr, &vise_linux_atfork_child_passthrough);
    --g_block_worker;
    if (mode == PreloadBoot::Disabled)
        return;
    if (mode == PreloadBoot::Deferred) {
        g_worker_gate.arm();
        return;
    }
    (void)loader_depth;
#else
    if (const char* disabled = std::getenv("VISE_LINUX_DISABLE");
        disabled != nullptr && std::string_view(disabled) == "1") {
        return;
    }
#endif
    try {
        (void)runtime().bootstrap({});
    } catch (...) {
    }
}

__attribute__((destructor, used)) void vise_linux_preload_fini()
{
    try {
        runtime().shutdown();
    } catch (...) {
    }
}

} // namespace

#if defined(__linux__)
// fork keeps one thread. The worker does not survive, and locks it held must
// not be taken before exec. Atomic store only: this runs in the child.
extern "C" __attribute__((visibility("hidden"))) void vise_linux_atfork_child_passthrough()
{
    g_passthrough_after_fork.store(true, std::memory_order_relaxed);
}
#endif

extern "C" {

#if defined(__linux__)
// Chain to libc, then start the deferred worker. dlopen is intentionally not
// a trigger: NSS and libgcc can dlopen before main, which would spawn the
// worker before pengvin's unshare(CLONE_NEWUSER).
VISE_INTERPOSE int unshare(int flags) noexcept
{
    cache_libc_interpose_targets(true);
    UnshareFn real = g_real_unshare.load(std::memory_order_acquire);
    if (real == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    const int rc = real(flags);
    const int saved_errno = errno;
    if (!g_passthrough_after_fork.load(std::memory_order_relaxed) &&
        vise::linux_preload::unshare_triggers_deferred_worker(rc)) {
        ensure_worker_started();
    }
    errno = saved_errno;
    return rc;
}

VISE_INTERPOSE int pthread_create(pthread_t* thread,
                                  const pthread_attr_t* attr,
                                  void* (*start_routine)(void*),
                                  void* arg) noexcept
{
    cache_libc_interpose_targets(true);
    PthreadCreateFn real = g_real_pthread_create.load(std::memory_order_acquire);
    if (real == nullptr) {
        if (!g_reported_resolve_failure.exchange(true, std::memory_order_relaxed)) {
            std::fprintf(stderr, "libvise_core.so: failed to resolve unshare or pthread_create\n");
        }
        return ENOSYS;
    }
    const int saved_errno = errno;
    // Before the host thread exists, so a runner that never calls unshare
    // still gets a worker. The depth guard covers our own std::thread.
    // A fork child only forwards: the worker thread did not survive fork.
    if (!g_passthrough_after_fork.load(std::memory_order_relaxed))
        ensure_worker_started();
    errno = saved_errno;
    return real(thread, attr, start_routine, arg);
}
#endif

VISE_CORE_API int VISE_CALL vise_core_bootstrap_utf8(const char* root_dir)
{
    try {
        return runtime().bootstrap(root_dir ? std::string_view(root_dir) : std::string_view{});
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API int VISE_CALL vise_core_bootstrap(const wchar_t* root_dir)
{
    try {
        if (!root_dir || root_dir[0] == L'\0')
            return runtime().bootstrap({});
        const std::filesystem::path p(root_dir);
        return runtime().bootstrap(path_to_utf8(p));
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API void VISE_CALL vise_core_shutdown(void)
{
    try {
        runtime().shutdown();
    } catch (...) {
    }
}

VISE_CORE_API int VISE_CALL vise_core_get_status(vise_core_status_info_t* out_status)
{
    if (!out_status || out_status->size < VISE_CORE_STATUS_INFO_V1_SIZE)
        return 0;

    const uint32_t requested_size = out_status->size;
    const uint32_t full_size = static_cast<uint32_t>(sizeof(vise_core_status_info_t));
    const uint32_t copy_size = (requested_size < full_size) ? requested_size : full_size;

    vise_core_status_info_t snapshot{};
    snapshot.size = copy_size;
    snapshot.state = g_state.load(std::memory_order_acquire);
    snapshot.loaded_plugins = g_loaded_plugins.load(std::memory_order_relaxed);
    snapshot.failed_plugins = g_failed_plugins.load(std::memory_order_relaxed);
    snapshot.matched_image_base = g_matched_image_base.load(std::memory_order_relaxed);
    snapshot.tick_count = g_tick_count.load(std::memory_order_relaxed);
    snapshot.luau_watch_active = g_luau_watch_active.load(std::memory_order_relaxed);
    snapshot.reserved = 0u;

    std::memcpy(out_status, &snapshot, copy_size);
    return 1;
}

VISE_CORE_API int VISE_CALL vise_core_reload_plugin(const char* name_or_path)
{
    try {
        return runtime().request_plugin_reload(name_or_path);
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API uint32_t VISE_CALL vise_core_get_reloadable_plugin_count(void)
{
    return g_state.load(std::memory_order_acquire) == VISE_CORE_ACTIVE
        ? g_reloadable_plugins.load(std::memory_order_relaxed) : 0u;
}

} // extern "C"
