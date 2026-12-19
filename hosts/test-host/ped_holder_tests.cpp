#include <csignal>
#include <vise/ped_spawn.hpp>

namespace {
using namespace vise::core;
uint32_t pins = 0u;
uint32_t releases = 0u;
uint32_t complete = 0u;
uintptr_t owner = 1u;
bool ready = true;

void handler(PedSpawnCall* call)
{
    call->result[0] = 0x123456u;
}

void pin(void* holder, void*)
{
    *static_cast<uint32_t*>(holder) = ++pins;
}

void release(void* holder, void*)
{
    if (*static_cast<uint32_t*>(holder))
        ++releases;
}

void release_faults(void*, void*)
{
#if defined(_WIN32)
    volatile std::uintptr_t fault_addr = 0x1000u;
    *reinterpret_cast<volatile int*>(fault_addr) = 1;
#else
    std::raise(SIGSEGV);
#endif
}

bool spawn(PedSpawnNative& state)
{
    NativeCallContext ctx{};
    ctx.push_u64(1u);
    ctx.push_u64(0u);
    ctx.push_u64(0u);
    ctx.push_f32(0.0f);
    return ped_spawn_native(&state, ctx) == VISE_OK && ctx.return_i32() == 1;
}
} // namespace

int main()
{
    PedSpawnNative state{};
    state.game = {reinterpret_cast<void*>(&handler), reinterpret_cast<void*>(&handler)};
    state.thread_ready = []() noexcept { return ready; };
    state.collector = []() noexcept { return owner; };
    state.finished = [](uintptr_t, uint32_t handle) noexcept { return handle <= complete; };
    state.pin_task = &pin;
    state.unpin_task = &release;
    for (unsigned i = 0; i < 32u; ++i) {
        if (!spawn(state))
            return 1;
    }
    if (spawn(state) || pins != 32u || releases)
        return 2;
    complete = 1u;
    owner = 2u;
    collect_ped_tasks(state);
    owner = 1u;
    ready = false;
    collect_ped_tasks(state);
    ready = true;
    if (releases || !spawn(state) || releases != 1u || pins != 33u)
        return 3;
    state.stopping = true;
    complete = pins;
    collect_ped_tasks(state);
    collect_ped_tasks(state);
    if (spawn(state) || state.pending != 0u || releases != pins)
        return 4;

    // An unpin that faults leaves the handle alone but must not keep shutdown
    // waiting for a task that will never be collected.
    PedSpawnNative faulting{};
    faulting.game = state.game;
    faulting.thread_ready = state.thread_ready;
    faulting.collector = state.collector;
    faulting.finished = state.finished;
    faulting.pin_task = &pin;
    faulting.unpin_task = &release_faults;
    if (!spawn(faulting) || faulting.pending != 1u)
        return 5;
    complete = pins;
    collect_ped_tasks(faulting);
    if (faulting.pending != 0u || !faulting.disabled)
        return 6;

    // The title's TLS load, unchanged and as a host that maps the title as a library rewrites it.
    uintptr_t thunk = 1u;
    const uint8_t original[9]{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    if (decode_title_tls_load(original, 0x1000u, thunk) != 0 || thunk != 0u)
        return 7;
    const uint8_t forward[9]{0xE8, 0x10, 0x00, 0x00, 0x00, 0x0F, 0x1F, 0x40, 0x00};
    if (decode_title_tls_load(forward, 0x1000u, thunk) != 1 || thunk != 0x1015u)
        return 8;
    const uint8_t backward[9]{0xE8, 0xF0, 0xFF, 0xFF, 0xFF, 0x0F, 0x1F, 0x40, 0x00};
    if (decode_title_tls_load(backward, 0x1000u, thunk) != 1 || thunk != 0x0FF5u)
        return 9;
    const uint8_t other[9]{0x65, 0x48, 0x8B, 0x14, 0x25, 0x58, 0x00, 0x00, 0x00};
    if (decode_title_tls_load(other, 0x1000u, thunk) != -1 || thunk != 0u ||
        decode_title_tls_load(nullptr, 0u, thunk) != -1)
        return 10;
    uint8_t code[17]{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x80,
                     0x70, 0x00, 0x00, 0x00, 0xC3};
    if (decode_title_tls_thunk(code) != 14)
        return 11;
    code[12] = 0x71; // not a multiple of 8
    if (decode_title_tls_thunk(code) != -1)
        return 12;
    code[12] = 0x00;
    code[13] = 0x04; // slot 128, past the array
    if (decode_title_tls_thunk(code) != -1)
        return 13;
    code[13] = 0x00;
    code[16] = 0x90; // no ret
    if (decode_title_tls_thunk(code) != -1 || decode_title_tls_thunk(nullptr) != -1)
        return 14;

    // VictoryBogdy 2.6.0: thunk at image_base - 0x10000, rel32 negative.
    constexpr uintptr_t base = 0x20000u;
    const uint8_t behind[9]{0xE8, 0xFB, 0xFF, 0xFE, 0xFF, 0x0F, 0x1F, 0x40, 0x00};
    if (decode_title_tls_load(behind, base, thunk) != 1 || thunk != base - 0x10000u)
        return 15;
    constexpr uintptr_t pin_load = base + 0x0381A110u + 0xDCu;
    const auto pin_rel = static_cast<int32_t>(
        static_cast<intptr_t>(base - 0x10000u) - static_cast<intptr_t>(pin_load) - 5);
    uint8_t pin_call[9]{0xE8, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x1F, 0x40, 0x00};
    pin_call[1] = static_cast<uint8_t>(static_cast<uint32_t>(pin_rel) & 0xFFu);
    pin_call[2] = static_cast<uint8_t>((static_cast<uint32_t>(pin_rel) >> 8) & 0xFFu);
    pin_call[3] = static_cast<uint8_t>((static_cast<uint32_t>(pin_rel) >> 16) & 0xFFu);
    pin_call[4] = static_cast<uint8_t>((static_cast<uint32_t>(pin_rel) >> 24) & 0xFFu);
    if (decode_title_tls_load(pin_call, pin_load, thunk) != 1 || thunk != base - 0x10000u)
        return 16;

    uint8_t slot14[17]{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x80,
                       0x70, 0x00, 0x00, 0x00, 0xC3};
    if (classify_title_tls_load(nullptr, pin_load, nullptr) != kTitleTlsUnread)
        return 17;
    if (classify_title_tls_load(original, pin_load, slot14) != kTitleTlsNotRedirect)
        return 18;
    // The redirect was decoded, but the thunk bytes were not readable. That must
    // not be cached as "no redirect".
    if (classify_title_tls_load(behind, base, nullptr) != kTitleTlsUnread ||
        classify_title_tls_load(pin_call, pin_load, nullptr) != kTitleTlsUnread)
        return 19;
    if (classify_title_tls_load(behind, base, slot14) != 14)
        return 20;
    slot14[16] = 0x90;
    if (classify_title_tls_load(behind, base, slot14) != kTitleTlsNotRedirect)
        return 21;
    return 0;
}
