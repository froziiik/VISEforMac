#include <vise/inline_hook.hpp>

#include <vise/fault_guard.hpp>

#include "hook_memory.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>

namespace vise::core {
namespace {

constexpr std::array<uint8_t, 6> abs_jump = {0xFFu, 0x25u, 0u, 0u, 0u, 0u};

void set_error(std::string* out_error, std::string_view message)
{
    if (out_error != nullptr)
        out_error->assign(message);
}

void write_abs_jmp64(uint8_t* dst, std::uintptr_t address) noexcept
{
    std::copy(abs_jump.begin(), abs_jump.end(), dst);
    const uint64_t addr64 = static_cast<uint64_t>(address);
    std::memcpy(dst + 6u, &addr64, sizeof(addr64));
}

bool code_range(std::uintptr_t address, std::size_t length) noexcept
{
    // x64 user code must be in the lower canonical half of the address space.
    constexpr uint64_t user_max = 0x00007FFFFFFFFFFFull;
    return address != 0u && address <= user_max && length != 0u &&
           length - 1u <= user_max - address;
}

struct CodeRead {
    std::uintptr_t address;
    std::span<uint8_t> bytes;
};

#if !VISE_NEAR_HOOK_WIN64
void read_thunk(void* user)
{
    const auto& request = *static_cast<CodeRead*>(user);
    std::memcpy(request.bytes.data(), reinterpret_cast<const void*>(request.address),
                request.bytes.size());
}
#endif

bool read_process_code(std::uintptr_t address, std::span<uint8_t> bytes, void*) noexcept
{
    if (!code_range(address, bytes.size()))
        return false;
#if VISE_NEAR_HOOK_WIN64
    const auto end = address + bytes.size();
    for (auto cursor = address; cursor < end;) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0u ||
            info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) != 0u)
            return false;
        const DWORD protection = info.Protect & 0xFFu;
        if (protection != PAGE_EXECUTE && protection != PAGE_EXECUTE_READ &&
            protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY)
            return false;
        const auto base = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        if (info.RegionSize > std::numeric_limits<std::uintptr_t>::max() - base ||
            base + info.RegionSize <= cursor)
            return false;
        cursor = std::min(end, base + info.RegionSize);
    }
    SIZE_T copied = 0u;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                             bytes.data(), bytes.size(), &copied) != 0 && copied == bytes.size();
#else
    CodeRead request{address, bytes};
    return !invoke_guarded(read_thunk, &request).faulted;
#endif
}

#if VISE_NEAR_HOOK_WIN64
class TrampolineBlock {
public:
    explicit TrampolineBlock(std::size_t size) noexcept : size_(size),
        data_(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) {}
    ~TrampolineBlock() noexcept
    {
        if (data_ != nullptr)
            (void)VirtualFree(data_, 0u, MEM_RELEASE);
    }
    TrampolineBlock(const TrampolineBlock&) = delete;
    TrampolineBlock& operator=(const TrampolineBlock&) = delete;
    uint8_t* data() const noexcept { return static_cast<uint8_t*>(data_); }
    bool make_executable() const noexcept
    {
        DWORD old = 0u;
        return VirtualProtect(data_, size_, PAGE_EXECUTE_READ, &old) != 0 &&
               FlushInstructionCache(GetCurrentProcess(), data_, size_) != 0;
    }
    void retain() noexcept { data_ = nullptr; }
private:
    std::size_t size_;
    void* data_;
};

// No allocation or C++ locks while other threads are suspended. The suspension
// helper holds the same process-wide mutex as the other code patchers.
hook_memory::PatchResult commit_patch(void* target, const InlineHookPatch& patch,
                                      bool restoring, const LmbRelay& relay,
                                      std::atomic<void*>* published = nullptr,
                                      void* trampoline = nullptr) noexcept
{
    const auto start = reinterpret_cast<std::uintptr_t>(target);
    hook_memory::OtherThreadsSuspended others;
    if (!others.suspend())
        return {"inline hook could not suspend process threads", false};
    // any_inside excludes its lower endpoint; include the entry instruction too.
    if (others.any_inside(start - 1u, start + patch.length) ||
        (relay.address != 0u &&
         others.any_inside(relay.address - 1u, relay.address + 28u + relay.patch_len)))
        return {"a thread is inside the inline hook window or LMB relay", false};

    std::array<uint8_t, InlineHookPatch::capacity> live{};
    const auto& expected = restoring ? patch.replacement : patch.original;
    if (!read_process_code(start, std::span(live).first(patch.length), nullptr) ||
        !std::equal(live.begin(), live.begin() + static_cast<std::ptrdiff_t>(patch.length),
                    expected.begin()))
        return {"inline hook target bytes changed before patching", false};
    if (relay.address != 0u) {
        std::array<uint8_t, 28u + LmbRelay::max_prologue> live_relay{};
        const auto length = 28u + relay.patch_len;
        if (!read_process_code(relay.address, std::span(live_relay).first(length), nullptr) ||
            !std::equal(live_relay.begin(),
                        live_relay.begin() + static_cast<std::ptrdiff_t>(length), relay.bytes.begin()))
            return {"LMB relay bytes changed before patching", false};
    }

    // At most two protection regions can intersect a <=64-byte patch. Preserve
    // each region separately, including a window straddling a page boundary.
    struct Protection {
        void* address = nullptr;
        std::size_t length = 0u;
        DWORD previous = 0u;
    };
    std::array<Protection, 2> protections{};
    std::size_t count = 0u;
    const auto restore_protection = [&]() noexcept {
        bool ok = true;
        while (count != 0u) {
            auto& item = protections[--count];
            DWORD ignored = 0u;
            if (!VirtualProtect(item.address, item.length, item.previous, &ignored))
                ok = false;
        }
        return ok;
    };
    for (auto cursor = start; cursor < start + patch.length;) {
        MEMORY_BASIC_INFORMATION info{};
        if (count == protections.size() ||
            VirtualQuery(reinterpret_cast<void*>(cursor), &info, sizeof(info)) == 0u) {
            (void)restore_protection();
            return {"inline hook target protection could not be queried", false};
        }
        const auto end = std::min(start + patch.length,
            reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize);
        auto& item = protections[count];
        item.address = reinterpret_cast<void*>(cursor);
        item.length = end - cursor;
        if (!VirtualProtect(item.address, item.length, PAGE_EXECUTE_READWRITE, &item.previous) &&
            !VirtualProtect(item.address, item.length, PAGE_READWRITE, &item.previous)) {
            (void)restore_protection();
            return {"inline hook target could not be made writable", false};
        }
        ++count;
        cursor = end;
    }
    void* previous = nullptr;
    if (published != nullptr)
        previous = published->exchange(trampoline, std::memory_order_acq_rel);
    const auto code = std::span(static_cast<uint8_t*>(target), patch.length);
    const bool committed = restoring ? patch.restore(code) : patch.apply(code);
    if (!committed && published != nullptr)
        published->store(previous, std::memory_order_release);
    const bool protected_again = restore_protection();
    const bool flushed = FlushInstructionCache(GetCurrentProcess(), target, patch.length) != 0;
    if (!committed)
        return {"inline hook target bytes changed before patching", false};
    if (!protected_again)
        return {"inline hook committed, but page protection could not be restored", true};
    if (!flushed)
        return {"inline hook committed, but instruction cache flush failed", true};
    return {nullptr, true};
}
#endif

} // namespace

bool decode_lmb_relay(std::uintptr_t entry, std::span<const uint8_t> expected,
                      HookCodeReader read, void* user, LmbRelay& out) noexcept
{
    out = {};
    const auto length = expected.size();
    if (read == nullptr || (length != 16u && length != 19u) || !code_range(entry, length + 1u))
        return false;
    LmbRelay candidate{};
    candidate.patch_len = length;
    if (!read(entry, std::span(candidate.entry).first(length), user) ||
        candidate.entry[0] != 0xE9u ||
        !std::all_of(candidate.entry.begin() + 5,
                     candidate.entry.begin() + static_cast<std::ptrdiff_t>(length),
                     [](uint8_t byte) { return byte == 0xCCu; }))
        return false;
    int32_t displacement = 0;
    std::memcpy(&displacement, candidate.entry.data() + 1u, sizeof(displacement));
    // entry is a canonical user address, so signed addition cannot overflow int64.
    const auto relay_signed = static_cast<int64_t>(entry) + 5 + displacement;
    if (relay_signed <= 0)
        return false;
    candidate.address = static_cast<std::uintptr_t>(relay_signed);
    const auto relay_length = 28u + length;
    if (!code_range(candidate.address, relay_length) ||
        (candidate.address < entry + length && candidate.address + relay_length > entry) ||
        !read(candidate.address, std::span(candidate.bytes).first(relay_length), user) ||
        !std::equal(abs_jump.begin(), abs_jump.end(), candidate.bytes.begin()) ||
        !std::equal(expected.begin(), expected.end(), candidate.bytes.begin() + 14) ||
        !std::equal(abs_jump.begin(), abs_jump.end(), candidate.bytes.begin() + 14 +
                    static_cast<std::ptrdiff_t>(length)))
        return false;
    uint64_t detour = 0u;
    uint64_t resume = 0u;
    std::memcpy(&detour, candidate.bytes.data() + 6u, sizeof(detour));
    std::memcpy(&resume, candidate.bytes.data() + 20u + length, sizeof(resume));
    if (resume != entry + length || !code_range(static_cast<std::uintptr_t>(detour), 1u) ||
        (detour >= entry && detour < entry + length) ||
        (detour >= candidate.address && detour < candidate.address + relay_length))
        return false;
    candidate.detour = static_cast<std::uintptr_t>(detour);
    std::array<uint8_t, 1> probe{};
    if (!read(candidate.detour, probe, user))
        return false;
    out = candidate;
    return true;
}

bool inspect_lmb_relay(const void* entry, std::span<const uint8_t> expected,
                       LmbRelay& out) noexcept
{
    return decode_lmb_relay(reinterpret_cast<std::uintptr_t>(entry), expected,
                            &read_process_code, nullptr, out);
}

bool InlineHookPatch::prepare(std::span<const uint8_t> snapshot, std::uintptr_t detour,
                              bool preserve_tail) noexcept
{
    *this = {};
    if (snapshot.size() < InlineHook::min_patch_len || snapshot.size() > capacity || detour == 0u)
        return false;
    length = snapshot.size();
    std::copy(snapshot.begin(), snapshot.end(), original.begin());
    replacement = original;
    write_abs_jmp64(replacement.data(), detour);
    if (!preserve_tail)
        std::fill(replacement.begin() + 14,
                  replacement.begin() + static_cast<std::ptrdiff_t>(length), uint8_t{0x90u});
    return true;
}

bool InlineHookPatch::apply(std::span<uint8_t> code) const noexcept
{
    if (length < InlineHook::min_patch_len || length > capacity || code.size() < length ||
        !std::equal(original.begin(), original.begin() + static_cast<std::ptrdiff_t>(length),
                    code.begin()))
        return false;
    std::memcpy(code.data(), replacement.data(), length);
    return true;
}

bool InlineHookPatch::restore(std::span<uint8_t> code) const noexcept
{
    if (length < InlineHook::min_patch_len || length > capacity || code.size() < length ||
        !std::equal(replacement.begin(), replacement.begin() + static_cast<std::ptrdiff_t>(length),
                    code.begin()))
        return false;
    std::memcpy(code.data(), original.data(), length);
    return true;
}

InlineHook::~InlineHook() noexcept
{
    (void)uninstall();
}

InlineHook::InlineHook(InlineHook&& other) noexcept
    : target_(std::exchange(other.target_, nullptr)),
      trampoline_(std::exchange(other.trampoline_, nullptr)),
      patch_(std::exchange(other.patch_, {})),
      relay_(std::exchange(other.relay_, {})),
      patch_len_(std::exchange(other.patch_len_, 0u)),
      installed_(std::exchange(other.installed_, false))
{
}

InlineHook& InlineHook::operator=(InlineHook&& other) noexcept
{
    if (this != &other && (!installed_ || uninstall())) {
        target_ = std::exchange(other.target_, nullptr);
        trampoline_ = std::exchange(other.trampoline_, nullptr);
        patch_ = std::exchange(other.patch_, {});
        relay_ = std::exchange(other.relay_, {});
        patch_len_ = std::exchange(other.patch_len_, 0u);
        installed_ = std::exchange(other.installed_, false);
    }
    return *this;
}

bool InlineHook::install(void* target, void* detour, std::span<const uint8_t> expected_prologue,
                         std::size_t patch_len, std::string* out_error,
                         std::atomic<void*>* out_trampoline)
{
    return install_impl(target, detour, expected_prologue, patch_len, false,
                         out_error, out_trampoline);
}

bool InlineHook::install_lmb_relay(void* target, void* detour,
                                   std::span<const uint8_t> expected_prologue,
                                   std::string* out_error, std::atomic<void*>* out_trampoline)
{
    return install_impl(target, detour, expected_prologue, expected_prologue.size(), true,
                         out_error, out_trampoline);
}

bool InlineHook::install_impl(void* target, void* detour,
                              std::span<const uint8_t> expected_prologue,
                              std::size_t patch_len, bool chain_lmb,
                              std::string* out_error, std::atomic<void*>* out_trampoline)
{
    if (out_error != nullptr)
        out_error->clear();

    if (installed_) {
        set_error(out_error, "inline hook is already installed");
        return false;
    }

    if (target == nullptr) {
        set_error(out_error, "inline hook target must not be null");
        return false;
    }

    if (detour == nullptr) {
        set_error(out_error, "inline hook detour must not be null");
        return false;
    }

    if (patch_len < min_patch_len || patch_len > max_patch_len) {
        set_error(out_error, "inline hook patch_len must be between 14 and 64 bytes");
        return false;
    }

    if (expected_prologue.empty() || expected_prologue.size() != patch_len) {
        set_error(out_error, "inline hook expected_prologue size must equal patch_len");
        return false;
    }

    const auto target_addr = reinterpret_cast<std::uintptr_t>(target);
    const auto detour_addr = reinterpret_cast<std::uintptr_t>(detour);
    if (target_addr > std::numeric_limits<std::uintptr_t>::max() - patch_len) {
        set_error(out_error, "inline hook target patch range overflows address space");
        return false;
    }

    if (detour_addr >= target_addr && detour_addr < target_addr + patch_len) {
        set_error(out_error, "inline hook detour must not overlap target patch range");
        return false;
    }

#if VISE_NEAR_HOOK_WIN64
    if (chain_lmb && out_trampoline != nullptr &&
        out_trampoline->load(std::memory_order_acquire) != nullptr) {
        set_error(out_error, "LMB chain already has a published original");
        return false;
    }
    LmbRelay relay{};
    std::array<uint8_t, max_patch_len> snapshot{};
    if (chain_lmb) {
        if (!inspect_lmb_relay(target, expected_prologue, relay) || relay.detour == detour_addr) {
            set_error(out_error, "inline hook target is not a validated LMB relay");
            return false;
        }
        std::copy_n(relay.entry.begin(), patch_len, snapshot.begin());
    } else if (!read_process_code(target_addr, std::span(snapshot).first(patch_len), nullptr) ||
               !std::equal(expected_prologue.begin(), expected_prologue.end(), snapshot.begin())) {
        set_error(out_error, "inline hook target prologue does not match expected bytes");
        return false;
    }
    InlineHookPatch patch{};
    if (!patch.prepare(std::span(snapshot).first(patch_len), detour_addr, chain_lmb))
        return false;
    const auto trampoline_size = chain_lmb ? min_patch_len : patch_len + min_patch_len;
    TrampolineBlock block(trampoline_size);
    auto* const tramp = block.data();
    if (tramp == nullptr) {
        set_error(out_error, "could not allocate inline hook trampoline");
        return false;
    }
    if (chain_lmb) {
        write_abs_jmp64(tramp, relay.address);
    } else {
        std::copy_n(snapshot.begin(), patch_len, tramp);
        write_abs_jmp64(tramp + patch_len, target_addr + patch_len);
    }
    if (!block.make_executable()) {
        set_error(out_error, "could not make inline hook trampoline executable");
        return false;
    }
    const auto result = commit_patch(target, patch, false, relay, out_trampoline, tramp);
    if (!result.committed) {
        set_error(out_error, result.error);
        return false;
    }
    block.retain();
    target_ = target;
    trampoline_ = tramp;
    patch_ = patch;
    relay_ = relay;
    patch_len_ = patch_len;
    installed_ = true;
    if (!result.ok())
        set_error(out_error, result.error);
    return true;
#else
    (void)chain_lmb;
    (void)out_trampoline;
    set_error(out_error, "inline hook is only supported on Windows x64");
    return false;
#endif
}

bool InlineHook::uninstall_keep_trampoline() noexcept
{
    return uninstall();
}

bool InlineHook::uninstall() noexcept
{
    if (!installed_ || target_ == nullptr || patch_len_ == 0u)
        return false;
#if VISE_NEAR_HOOK_WIN64
    const auto result = commit_patch(target_, patch_, true, relay_);
    if (!result.committed)
        return false;
    // Published originals and executable blocks survive both clean reclamation
    // and a refused uninstall: a caller may already be inside the old detour.
    target_ = nullptr;
    trampoline_ = nullptr;
    patch_ = {};
    relay_ = {};
    patch_len_ = 0u;
    installed_ = false;
    return true;
#else
    return false;
#endif
}

void* InlineHook::trampoline() const noexcept
{
    return trampoline_;
}

bool InlineHook::installed() const noexcept
{
    return installed_;
}

} // namespace vise::core
