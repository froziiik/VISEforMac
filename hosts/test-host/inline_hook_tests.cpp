#include <vise/inline_hook.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_TEST_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  define VISE_TEST_WIN64 0
#endif

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

#include "hook_test_page.hpp"

namespace {

using vise::core::InlineHook;

using TargetFn = int64_t (*)(int64_t);

TargetFn g_trampoline = nullptr;
int g_detour_calls = 0;

int64_t detour_add_100(int64_t x)
{
    ++g_detour_calls;
    const int64_t original_result = g_trampoline != nullptr ? g_trampoline(x) : 0;
    return original_result + 100;
}

void* fn_to_void_ptr(TargetFn fn) noexcept
{
    void* ptr = nullptr;
    static_assert(sizeof(TargetFn) == sizeof(void*));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

bool test_argument_validation()
{
    InlineHook hook;
    CHECK(!hook.installed());
    CHECK(hook.trampoline() == nullptr);
    CHECK(!hook.uninstall());

    std::array<uint8_t, 16> prologue{};
    std::string error;

    // Null target.
    CHECK(!hook.install(nullptr,
                        fn_to_void_ptr(&detour_add_100),
                        prologue,
                        prologue.size(),
                        &error));
    CHECK(!error.empty());
    CHECK(!hook.installed());

    // Null detour.
    CHECK(!hook.install(prologue.data(), nullptr, prologue, prologue.size(), &error));
    CHECK(!error.empty());

    // Patch length too short (< 14).
    CHECK(!hook.install(prologue.data(),
                        fn_to_void_ptr(&detour_add_100),
                        std::span<const uint8_t>(prologue.data(), 13u),
                        13u,
                        &error));
    CHECK(!error.empty());

    // Patch length too long (> 64).
    std::array<uint8_t, 65> huge_prologue{};
    CHECK(!hook.install(huge_prologue.data(),
                        fn_to_void_ptr(&detour_add_100),
                        huge_prologue,
                        65u,
                        &error));
    CHECK(!error.empty());

    // Empty prologue.
    CHECK(!hook.install(prologue.data(),
                        fn_to_void_ptr(&detour_add_100),
                        std::span<const uint8_t>{},
                        16u,
                        &error));
    CHECK(!error.empty());

    // Prologue size mismatch vs patch_len.
    CHECK(!hook.install(prologue.data(),
                        fn_to_void_ptr(&detour_add_100),
                        std::span<const uint8_t>(prologue.data(), 15u),
                        16u,
                        &error));
    CHECK(!error.empty());

    // Self-hook (target == detour) and overlapping detour within [target, target + patch_len).
    error.clear();
    CHECK(!hook.install(prologue.data(),
                        prologue.data(),
                        prologue,
                        prologue.size(),
                        &error));
    CHECK(error.find("overlap") != std::string::npos);

    error.clear();
    CHECK(!hook.install(prologue.data(),
                        prologue.data() + 7u,
                        prologue,
                        prologue.size(),
                        &error));
    CHECK(error.find("overlap") != std::string::npos);

    // Address-space overflow for target + patch_len.
    error.clear();
    void* near_max_target =
        reinterpret_cast<void*>(std::numeric_limits<std::uintptr_t>::max() - 8u);
    CHECK(!hook.install(near_max_target,
                        fn_to_void_ptr(&detour_add_100),
                        prologue,
                        prologue.size(),
                        &error));
    CHECK(error.find("overflow") != std::string::npos);

    return true;
}

// A deliberately bounded executable-code reader: every truncated request is
// refused before the decoder can touch memory outside either buffer.
struct RelayFixture {
    static constexpr std::uintptr_t entry_address = 0x10000u;
    static constexpr std::uintptr_t relay_address = 0x18000u;
    static constexpr std::uintptr_t detour_address = 0x20000u;
    std::array<uint8_t, 19> entry{};
    std::array<uint8_t, 47> relay{};
    std::size_t entry_size = 0u;
    std::size_t relay_size = 0u;

    static bool read(std::uintptr_t address, std::span<uint8_t> bytes, void* user) noexcept
    {
        const auto& fixture = *static_cast<RelayFixture*>(user);
        if (address == detour_address && bytes.size() == 1u) {
            bytes[0] = 0xC3u;
            return true;
        }
        const uint8_t* source = nullptr;
        if (address == entry_address && bytes.size() <= fixture.entry_size)
            source = fixture.entry.data();
        if (address == relay_address && bytes.size() <= fixture.relay_size)
            source = fixture.relay.data();
        if (source == nullptr)
            return false;
        std::memcpy(bytes.data(), source, bytes.size());
        return true;
    }

    explicit RelayFixture(std::span<const uint8_t> expected)
        : entry_size(expected.size()), relay_size(28u + expected.size())
    {
        entry.fill(0xCCu);
        entry[0] = 0xE9u;
        const auto displacement = static_cast<int32_t>(
            static_cast<int64_t>(relay_address) - static_cast<int64_t>(entry_address + 5u));
        std::memcpy(entry.data() + 1u, &displacement, sizeof(displacement));
        const std::array<uint8_t, 6> jump{0xFFu, 0x25u, 0u, 0u, 0u, 0u};
        std::copy(jump.begin(), jump.end(), relay.begin());
        const uint64_t detour = detour_address;
        std::memcpy(relay.data() + 6u, &detour, sizeof(detour));
        std::copy(expected.begin(), expected.end(), relay.begin() + 14);
        std::copy(jump.begin(), jump.end(), relay.begin() + 14 +
                    static_cast<std::ptrdiff_t>(expected.size()));
        const uint64_t resume = entry_address + expected.size();
        std::memcpy(relay.data() + 20u + expected.size(), &resume, sizeof(resume));
    }
};

bool test_portable_lmb_relay_and_patch()
{
    constexpr std::array<uint8_t, 16> text = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78,
    };
    constexpr std::array<uint8_t, 19> change = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
        0x55, 0x53, 0x48, 0x81, 0xEC, 0x38, 0x07, 0x00, 0x00,
    };
    for (const auto expected : {std::span<const uint8_t>(text), std::span<const uint8_t>(change)}) {
        using vise::core::InlineHookPatch;
        using vise::core::LmbRelay;
        using vise::core::decode_lmb_relay;
        RelayFixture fixture(expected);
        LmbRelay decoded{};
        const auto decode = [&]() {
            return decode_lmb_relay(RelayFixture::entry_address, expected,
                                     &RelayFixture::read, &fixture, decoded);
        };
        CHECK(decode()); // forward rel32
        CHECK(decoded.address == RelayFixture::relay_address);
        CHECK(decoded.detour == RelayFixture::detour_address);
        CHECK(decoded.patch_len == expected.size());
        CHECK(std::equal(decoded.entry.begin(), decoded.entry.begin() +
                         static_cast<std::ptrdiff_t>(expected.size()), fixture.entry.begin()));
        CHECK(decoded.bytes == fixture.relay);
        const int32_t backwards = -0x8005;
        std::memcpy(fixture.entry.data() + 1u, &backwards, sizeof(backwards));
        const auto backward_reader = [](std::uintptr_t address, std::span<uint8_t> bytes,
                                         void* user) noexcept {
            return RelayFixture::read(address == 0x8000u ? RelayFixture::relay_address : address,
                                       bytes, user);
        };
        CHECK(decode_lmb_relay(RelayFixture::entry_address, expected, backward_reader,
                                &fixture, decoded));
        CHECK(decoded.address == 0x8000u);
        fixture = RelayFixture(expected);

        // The same patch-image operations are used by native install/uninstall.
        InlineHookPatch patch;
        CHECK(patch.prepare(expected, 0x30000u));
        std::array<uint8_t, 64> code{};
        std::copy(expected.begin(), expected.end(), code.begin());
        code[expected.size()] = 0xC3u;
        const auto stock = code;
        CHECK(patch.apply(code));
        CHECK(code[14] == 0x90u && code[expected.size() - 1u] == 0x90u);
        CHECK(code[expected.size()] == 0xC3u);
        CHECK(patch.restore(code));
        CHECK(code == stock);
        CHECK(!patch.restore(code));

        CHECK(patch.prepare(std::span(fixture.entry).first(expected.size()), 0x30000u, true));
        std::copy_n(fixture.entry.begin(), expected.size(), code.begin());
        const auto lmb_entry = code;
        CHECK(!patch.apply(std::span(code).first(expected.size() - 1u)));
        CHECK(code == lmb_entry);
        CHECK(patch.apply(code));
        CHECK(code[0] == 0xFFu && code[1] == 0x25u);
        CHECK(code[14] == 0xCCu && code[expected.size() - 1u] == 0xCCu);
        CHECK(code[expected.size()] == 0xC3u);
        const auto owned = code;
        code[6] ^= 1u; // a successor now owns the entry
        const auto successor = code;
        CHECK(!patch.restore(code));
        CHECK(code == successor);
        code = owned;
        CHECK(patch.restore(code));
        CHECK(code == lmb_entry);
        CHECK(!std::equal(expected.begin(), expected.end(), code.begin()));

        const auto valid = fixture;
        // Every missing byte in either the entry or relay fails closed.
        for (std::size_t size = 0u; size < expected.size(); ++size) {
            fixture.entry_size = size;
            CHECK(!decode());
            CHECK(decoded.address == 0u && decoded.detour == 0u);
        }
        fixture = valid;
        for (std::size_t size = 0u; size < valid.relay_size; ++size) {
            fixture.relay_size = size;
            CHECK(!decode());
        }
        fixture = valid;
        // A JumpHook leaves stock instruction tails after its five-byte E9.
        std::copy(expected.begin() + 5, expected.end(), fixture.entry.begin() + 5);
        CHECK(!decode());
        fixture = valid;
        fixture.entry[expected.size() - 1u] = 0x90u;
        CHECK(!decode());
        fixture = valid;
        std::copy(expected.begin(), expected.end(), fixture.entry.begin());
        CHECK(!decode()); // stock is handled only by strict installation
        fixture = valid;
        fixture.entry[0] = 0xFFu;
        CHECK(!decode());
        // Corruption of any part of either FF25 or the copied stock bytes fails.
        for (std::size_t offset = 0u; offset < valid.relay_size; ++offset) {
            fixture = valid;
            fixture.relay[offset] ^= 0x80u;
            CHECK(!decode());
        }
        fixture = valid;
        const int32_t inside_entry = -5;
        std::memcpy(fixture.entry.data() + 1u, &inside_entry, sizeof(inside_entry));
        CHECK(!decode());
        fixture = valid;
        const int32_t below_zero = std::numeric_limits<int32_t>::min();
        std::memcpy(fixture.entry.data() + 1u, &below_zero, sizeof(below_zero));
        CHECK(!decode());
        fixture = valid;
        const uint64_t resume_to_entry = RelayFixture::entry_address;
        std::memcpy(fixture.relay.data() + 20u + expected.size(), &resume_to_entry, sizeof(resume_to_entry));
        CHECK(!decode());
        fixture = valid;
        const uint64_t null_target = 0u;
        std::memcpy(fixture.relay.data() + 6u, &null_target, sizeof(null_target));
        CHECK(!decode());
        CHECK(!decode_lmb_relay(0u, expected, &RelayFixture::read, &fixture, decoded));
        CHECK(!decode_lmb_relay(std::numeric_limits<std::uintptr_t>::max() - 3u,
                                 expected, &RelayFixture::read, &fixture, decoded));
        CHECK(!decode_lmb_relay(RelayFixture::entry_address, expected, nullptr, nullptr, decoded));
        CHECK(!decode_lmb_relay(RelayFixture::entry_address, expected.first(14u),
                                 &RelayFixture::read, &fixture, decoded));
        CHECK(!patch.prepare(expected.first(13u), 0x30000u));
        CHECK(!patch.apply(code));
        CHECK(!patch.restore(code));
    }
    return true;
}

#if VISE_TEST_WIN64

TargetFn g_foreign_original = nullptr;
std::atomic<void*> g_chain_original{nullptr};
int g_foreign_calls = 0;
int g_stock_calls = 0;

int64_t foreign_hook(int64_t value)
{
    ++g_foreign_calls;
    if (value == 2)
        return 1002;
    ++g_stock_calls;
    return g_foreign_original(value) + 10;
}

int64_t chain_hook(int64_t value)
{
    if (value == 1)
        return 2001;
    const auto original = reinterpret_cast<TargetFn>(g_chain_original.load(std::memory_order_acquire));
    return original != nullptr ? original(value) + 100 : -1;
}

hook_test::IatOverride::VirtualProtectFn g_real_protect = nullptr;
uint8_t* g_mutate_before_commit = nullptr;

BOOL WINAPI mutate_before_commit(LPVOID address, SIZE_T length, DWORD protection, PDWORD previous)
{
    const BOOL result = g_real_protect(address, length, protection, previous);
    // Trampoline protection happens after both snapshots, before suspension.
    if (result != FALSE && g_mutate_before_commit != nullptr && protection == PAGE_EXECUTE_READ) {
        auto* const byte = std::exchange(g_mutate_before_commit, nullptr);
        DWORD old = 0u;
        if (g_real_protect(byte, 1u, PAGE_READWRITE, &old)) {
            *byte ^= 1u;
            DWORD ignored = 0u;
            (void)g_real_protect(byte, 1u, old, &ignored);
            (void)FlushInstructionCache(GetCurrentProcess(), byte, 1u);
        }
    }
    return result;
}

bool test_win64_lmb_chain()
{
    constexpr std::array<uint8_t, 19> change = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
        0x55, 0x53, 0x48, 0x81, 0xEC, 0x38, 0x07, 0x00, 0x00,
    };
    constexpr std::array<uint8_t, 16> text = {
        0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x78,
    };
    for (const auto expected : {std::span<const uint8_t>(text), std::span<const uint8_t>(change)}) {
        hook_test::CodePage page;
        CHECK(page.allocate());
        auto* const entry = page.bytes + 0x100u;
        auto* const relay = page.bytes + 0x1200u;
        RelayFixture fixture(expected);
        const int32_t displacement = static_cast<int32_t>(relay - (entry + 5u));
        std::memcpy(fixture.entry.data() + 1u, &displacement, sizeof(displacement));
        const auto foreign = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&foreign_hook));
        const auto resume = static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(entry + expected.size()));
        std::memcpy(fixture.relay.data() + 6u, &foreign, sizeof(foreign));
        std::memcpy(fixture.relay.data() + 20u + expected.size(), &resume, sizeof(resume));
        std::copy_n(fixture.entry.begin(), expected.size(), entry);
        std::copy_n(fixture.relay.begin(), fixture.relay_size, relay);
        auto* body = entry + expected.size();
        constexpr std::array<uint8_t, 4> result = {0x48, 0x8D, 0x41, 0x07};
        std::copy(result.begin(), result.end(), body);
        body += result.size();
        std::copy(expected.begin() + 12, expected.end(), body);
        body[2] = 0xC4u; // sub rsp, N -> add rsp, N
        body += expected.size() - 12u;
        constexpr std::array<uint8_t, 13> pops = {
            0x5B, 0x5D, 0x5F, 0x5E, 0x41, 0x5C, 0x41, 0x5D,
            0x41, 0x5E, 0x41, 0x5F, 0xC3,
        };
        std::copy(pops.begin(), pops.end(), body);
        CHECK(page.protect(0u, 2u * hook_test::CodePage::size, PAGE_EXECUTE_READ));
        g_foreign_original = reinterpret_cast<TargetFn>(relay + 14u);
        g_chain_original.store(nullptr);
        g_foreign_calls = 0;
        g_stock_calls = 0;
        const auto target = reinterpret_cast<TargetFn>(entry);
        CHECK(target(3) == 20);
        CHECK(g_foreign_calls == 1 && g_stock_calls == 1);
        vise::core::LmbRelay decoded{};
        CHECK(vise::core::inspect_lmb_relay(entry, expected, decoded));
        CHECK(decoded.address == reinterpret_cast<std::uintptr_t>(relay));
        InlineHook hook;
        std::string error;
        CHECK(!hook.install(entry, fn_to_void_ptr(&chain_hook), expected, expected.size(), &error));
        CHECK(std::equal(expected.begin(), expected.end(), relay + 14u));
        // Both the first instruction and the middle of either code window are unsafe.
        for (auto* parked_at : {entry, entry + 5u, relay, relay + 14u}) {
            hook_test::ParkedThread thread;
            CHECK(thread.park_at(parked_at));
            CHECK(!hook.install_lmb_relay(entry, fn_to_void_ptr(&chain_hook), expected,
                                           &error, &g_chain_original));
            CHECK(g_chain_original.load() == nullptr);
            CHECK(std::equal(fixture.entry.begin(), fixture.entry.begin() +
                              static_cast<std::ptrdiff_t>(expected.size()), entry));
        }
        // A stale entry snapshot and a stale relay snapshot both abort the write.
        for (auto* changed_byte : {entry + 5u, relay + 14u}) {
            const auto saved = *changed_byte;
            {
                hook_test::IatOverride imports;
                CHECK(imports.install("VirtualProtect", &mutate_before_commit, g_real_protect));
                g_mutate_before_commit = changed_byte;
                CHECK(!hook.install_lmb_relay(entry, fn_to_void_ptr(&chain_hook), expected,
                                               &error, &g_chain_original));
                CHECK(g_mutate_before_commit == nullptr);
                CHECK(*changed_byte != saved);
                CHECK(g_chain_original.load() == nullptr);
                CHECK(!hook.installed());
            }
            CHECK(hook_test::write_code_byte(changed_byte, saved));
        }
        CHECK(hook.install_lmb_relay(entry, fn_to_void_ptr(&chain_hook), expected,
                                      &error, &g_chain_original));
        CHECK(error.empty());
        CHECK(hook.installed());
        CHECK(hook.trampoline() == g_chain_original.load());
        const auto* trampoline = static_cast<const uint8_t*>(hook.trampoline());
        CHECK(trampoline[0] == 0xFFu && trampoline[1] == 0x25u);
        uint64_t chained_to = 0u;
        std::memcpy(&chained_to, trampoline + 6u, sizeof(chained_to));
        CHECK(chained_to == reinterpret_cast<std::uintptr_t>(relay));
        CHECK(entry[14] == 0xCCu && entry[expected.size() - 1u] == 0xCCu);
        g_foreign_calls = 0;
        g_stock_calls = 0;
        CHECK(target(1) == 2001);
        CHECK(g_foreign_calls == 0 && g_stock_calls == 0);
        CHECK(target(2) == 1102);
        CHECK(g_foreign_calls == 1 && g_stock_calls == 0);
        CHECK(target(3) == 120);
        CHECK(g_foreign_calls == 2 && g_stock_calls == 1);
        const auto published = g_chain_original.load();
        CHECK(!hook.install_lmb_relay(entry, fn_to_void_ptr(&chain_hook), expected,
                                       &error, &g_chain_original));
        CHECK(g_chain_original.load() == published);
        const auto owned_byte = entry[6];
        CHECK(hook_test::write_code_byte(entry + 6u, static_cast<uint8_t>(owned_byte ^ 1u)));
        CHECK(!hook.uninstall());
        CHECK(hook.installed() && g_chain_original.load() == published);
        CHECK(chain_hook(3) == 120); // a successor can still forward through VISE
        CHECK(hook_test::write_code_byte(entry + 6u, owned_byte));
        {
            hook_test::ParkedThread thread;
            CHECK(thread.park_at(relay + 14u));
            CHECK(!hook.uninstall());
            CHECK(g_chain_original.load() == published);
        }
        CHECK(hook.uninstall());
        CHECK(std::equal(fixture.entry.begin(), fixture.entry.begin() +
                          static_cast<std::ptrdiff_t>(expected.size()), entry));
        CHECK(g_chain_original.load() == published);
        CHECK(target(2) == 1002 && target(3) == 20);
        CHECK(reinterpret_cast<TargetFn>(published)(3) == 20);
        InlineHook restarted;
        CHECK(!restarted.install_lmb_relay(entry, fn_to_void_ptr(&chain_hook), expected,
                                            &error, &g_chain_original));
        CHECK(g_chain_original.load() == published);
        // A non-executable or truncated relay is never accepted by the live reader.
        CHECK(page.protect(hook_test::CodePage::size, hook_test::CodePage::size, PAGE_READWRITE));
        CHECK(!vise::core::inspect_lmb_relay(entry, expected, decoded));
        CHECK(page.protect(hook_test::CodePage::size, hook_test::CodePage::size,
                            PAGE_EXECUTE_READ | PAGE_GUARD));
        CHECK(!vise::core::inspect_lmb_relay(entry, expected, decoded));
        CHECK(page.protect(hook_test::CodePage::size, hook_test::CodePage::size, PAGE_EXECUTE_READ));
        const int32_t outside = static_cast<int32_t>(hook_test::CodePage::size * 2u -
                                                    0x100u - 5u - 8u);
        DWORD old_protection = 0u;
        CHECK(VirtualProtect(entry, expected.size(), PAGE_READWRITE, &old_protection));
        std::memcpy(entry + 1u, &outside, sizeof(outside));
        CHECK(page.protect(0u, hook_test::CodePage::size, PAGE_EXECUTE_READ));
        CHECK(!vise::core::inspect_lmb_relay(entry, expected, decoded));
        g_chain_original.store(nullptr);
        g_foreign_original = nullptr;
    }
    return true;
}

bool test_win64_inline_hook_lifecycle()
{
    // Synthetic Windows x64 function with a 16-byte register-saving prologue
    // and no RIP-relative instructions in the patched region; returns rcx + 7.
    static constexpr uint8_t synthetic_code[] = {
        // 16-byte prologue (patch_len = 16):
        0x41, 0x57,             // push r15
        0x41, 0x56,             // push r14
        0x41, 0x55,             // push r13
        0x41, 0x54,             // push r12
        0x56,                   // push rsi
        0x57,                   // push rdi
        0x55,                   // push rbp
        0x53,                   // push rbx
        0x48, 0x83, 0xEC, 0x28, // sub rsp, 0x28
        // Body:
        0x48, 0x8D, 0x41, 0x07, // lea rax, [rcx + 7]
        // Epilogue:
        0x48, 0x83, 0xC4, 0x28, // add rsp, 0x28
        0x5B,                   // pop rbx
        0x5D,                   // pop rbp
        0x5F,                   // pop rdi
        0x5E,                   // pop rsi
        0x41, 0x5C,             // pop r12
        0x41, 0x5D,             // pop r13
        0x41, 0x5E,             // pop r14
        0x41, 0x5F,             // pop r15
        0xC3,                   // ret
    };
    constexpr std::size_t patch_len = 16u;
    static_assert(sizeof(synthetic_code) == 37u);

    void* code_page = VirtualAlloc(nullptr,
                                   4096u,
                                   MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE);
    CHECK(code_page != nullptr);

    struct PageGuard {
        void* ptr = nullptr;
        ~PageGuard()
        {
            if (ptr != nullptr)
                (void)VirtualFree(ptr, 0, MEM_RELEASE);
        }
    } guard{code_page};

    std::memcpy(code_page, synthetic_code, sizeof(synthetic_code));
    DWORD old_prot = 0;
    CHECK(VirtualProtect(code_page, sizeof(synthetic_code), PAGE_EXECUTE_READ, &old_prot) != 0);
    (void)FlushInstructionCache(GetCurrentProcess(), code_page, sizeof(synthetic_code));

    const auto target_fn = reinterpret_cast<TargetFn>(code_page);
    CHECK(target_fn(10) == 17);
    CHECK(target_fn(-7) == 0);

    const std::span<const uint8_t> expected_prologue(synthetic_code, patch_len);

    // 1. Prologue mismatch must reject cleanly without modifying target bytes.
    {
        std::array<uint8_t, patch_len> wrong_prologue{};
        std::memcpy(wrong_prologue.data(), synthetic_code, patch_len);
        wrong_prologue[patch_len - 1u] ^= 0xFFu;

        InlineHook hook;
        std::string error;
        CHECK(!hook.install(code_page,
                            reinterpret_cast<void*>(&detour_add_100),
                            wrong_prologue,
                            patch_len,
                            &error));
        CHECK(!error.empty());
        CHECK(!hook.installed());
        CHECK(hook.trampoline() == nullptr);
        CHECK(std::memcmp(code_page, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
    }

    // 2. Install, verify detour + trampoline + NOP padding, move, and uninstall.
    {
        g_detour_calls = 0;
        g_trampoline = nullptr;

        InlineHook hook;
        std::string error = "stale";
        CHECK(hook.install(code_page,
                           reinterpret_cast<void*>(&detour_add_100),
                           expected_prologue,
                           patch_len,
                           &error));
        CHECK(error.empty());
        CHECK(hook.installed());
        CHECK(hook.trampoline() != nullptr);

        // Verify patched prologue layout: FF 25 00 00 00 00 <detour> 90 90.
        const auto* live = static_cast<const uint8_t*>(code_page);
        CHECK(live[0] == 0xFFu && live[1] == 0x25u && live[2] == 0x00u &&
              live[3] == 0x00u && live[4] == 0x00u && live[5] == 0x00u);
        uint64_t patched_detour = 0;
        std::memcpy(&patched_detour, live + 6u, sizeof(patched_detour));
        CHECK(patched_detour ==
              static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(&detour_add_100)));
        CHECK(live[14] == 0x90u);
        CHECK(live[15] == 0x90u);

        g_trampoline = reinterpret_cast<TargetFn>(hook.trampoline());
        CHECK(target_fn(10) == 117);
        CHECK(g_detour_calls == 1);
        CHECK(target_fn(35) == 142);
        CHECK(g_detour_calls == 2);

        // Re-installing on an already-installed hook must fail without disturbing it.
        CHECK(!hook.install(code_page,
                            reinterpret_cast<void*>(&detour_add_100),
                            expected_prologue,
                            patch_len,
                            &error));
        CHECK(!error.empty());
        CHECK(hook.installed());
        CHECK(target_fn(0) == 107);
        CHECK(g_detour_calls == 3);

        // Move construction and move assignment preserve active hook ownership.
        InlineHook moved(std::move(hook));
        CHECK(!hook.installed());
        CHECK(hook.trampoline() == nullptr);
        CHECK(moved.installed());
        CHECK(moved.trampoline() == reinterpret_cast<void*>(g_trampoline));
        CHECK(target_fn(5) == 112);
        CHECK(g_detour_calls == 4);

        InlineHook assigned;
        assigned = std::move(moved);
        CHECK(!moved.installed());
        CHECK(moved.trampoline() == nullptr);
        CHECK(assigned.installed());
        CHECK(target_fn(6) == 113);
        CHECK(g_detour_calls == 5);

        // Uninstall restores exact original bytes and behavior.
        CHECK(assigned.uninstall());
        CHECK(!assigned.installed());
        CHECK(assigned.trampoline() == nullptr);
        CHECK(!assigned.uninstall());
        g_trampoline = nullptr;

        CHECK(std::memcmp(code_page, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
        CHECK(g_detour_calls == 5);
    }

    // 3. Destructor automatically restores original bytes and behavior.
    {
        g_detour_calls = 0;
        g_trampoline = nullptr;
        TargetFn stale_trampoline = nullptr;

        {
            InlineHook scoped_hook;
            CHECK(scoped_hook.install(code_page,
                                      reinterpret_cast<void*>(&detour_add_100),
                                      expected_prologue,
                                      patch_len));
            g_trampoline = reinterpret_cast<TargetFn>(scoped_hook.trampoline());
            CHECK(target_fn(20) == 127);
            CHECK(g_detour_calls == 1);
            stale_trampoline = g_trampoline;
        }

        // A thread that read the trampoline before the uninstall may still run it.
        MEMORY_BASIC_INFORMATION info{};
        CHECK(VirtualQuery(reinterpret_cast<void*>(stale_trampoline), &info, sizeof(info)) != 0);
        CHECK(info.State == MEM_COMMIT);
        CHECK(stale_trampoline(20) == 27);

        g_trampoline = nullptr;
        CHECK(std::memcmp(code_page, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(20) == 27);
        CHECK(g_detour_calls == 1);
    }

    // 4. uninstall_keep_trampoline restores the target but leaves the trampoline
    //    callable, for a thread that took the detour just before.
    {
        g_detour_calls = 0;
        g_trampoline = nullptr;

        InlineHook hook;
        CHECK(hook.install(code_page,
                           reinterpret_cast<void*>(&detour_add_100),
                           expected_prologue,
                           patch_len));
        const auto kept = reinterpret_cast<TargetFn>(hook.trampoline());
        CHECK(kept != nullptr);
        CHECK(hook.uninstall_keep_trampoline());
        CHECK(!hook.installed());
        CHECK(hook.trampoline() == nullptr);
        CHECK(!hook.uninstall_keep_trampoline());
        CHECK(!hook.uninstall());
        CHECK(std::memcmp(code_page, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(20) == 27);
        CHECK(kept(20) == 27); // still runs the original
        CHECK(g_detour_calls == 0);
        (void)VirtualFree(reinterpret_cast<void*>(kept), 0, MEM_RELEASE);
    }

    return true;
}

#endif // VISE_TEST_WIN64

} // namespace

int main()
{
    if (!test_argument_validation() || !test_portable_lmb_relay_and_patch())
        return 1;
#if VISE_TEST_WIN64
    if (!test_win64_inline_hook_lifecycle() || !test_win64_lmb_chain())
        return 1;
#endif

    std::puts("VISE inline hook tests passed");
    return 0;
}
