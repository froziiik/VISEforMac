#include <vise/ped_spawn.hpp>

#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vise::core {
namespace {

constexpr uint64_t kCreatePedOutfitVariantHash = 0x84FAC91ED5FE7B56ull;

using GameNativeHandler = void (*)(PedSpawnCall*);

constexpr std::size_t kMaxArgs = 32u;
// PED::_CREATE_PED_OUTFIT rejects |x| or |y| at or beyond this bound.
constexpr float kSpawnCoordLimit = 32768.0f;

float pos_x(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo));
}

float pos_y(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
}

float pos_z(uint64_t hi) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(hi));
}

struct HandlerCall {
    GameNativeHandler handler = nullptr;
    PedSpawnCall ctx{};
};

void call_handler_thunk(void* user)
{
    auto& call = *static_cast<HandlerCall*>(user);
    call.handler(&call.ctx);
}

struct PinCall {
    void (*fn)(void*, void*) = nullptr;
    void* holder = nullptr;
    void* task = nullptr;
};

void pin_thunk(void* user)
{
    auto& call = *static_cast<PinCall*>(user);
    call.fn(call.holder, call.task);
}

bool pin_task_guarded(PedSpawnNative& native, PedSpawnNative::Holder& holder,
                      uintptr_t owner, void* task) noexcept
{
    if (!native.pin_task || !task)
        return true;
    PinCall call{native.pin_task, holder.words.data(), task};
    const FaultReport report = invoke_guarded(pin_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault("pin_task", reinterpret_cast<const void*>(native.pin_task), report);
        return false;
    }
    if (native.unpin_task && owner != 0u) {
        if (!holder.words[0])
            return false;
        holder.collector = owner;
        native.pending.fetch_add(1u, std::memory_order_release);
    }
    return true;
}

bool call_handler(const PedSpawnNative& native, const char* step, void* handler,
                  uint64_t* args, uint32_t count, uint64_t* result) noexcept
{
    if (!handler || count > kMaxArgs || (count > 0u && !args))
        return false;
    alignas(32) uint64_t arg_cells[kMaxArgs]{};
    alignas(32) uint64_t result_cells[16]{};
    for (uint32_t i = 0u; i < count && i < kMaxArgs; ++i)
        arg_cells[i] = args[i];

    HandlerCall call{
        reinterpret_cast<GameNativeHandler>(handler),
        PedSpawnCall{arg_cells, result_cells, static_cast<int32_t>(count), 0},
    };
    const FaultReport report = invoke_guarded(call_handler_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault(step, handler, report);
        return false;
    }
    if (result)
        *result = result_cells[0];
    return true;
}

} // namespace

int32_t decode_title_tls_load(const uint8_t* load, uintptr_t at, uintptr_t& out_thunk) noexcept
{
    out_thunk = 0u;
    if (!load)
        return -1;
    constexpr uint8_t original[title_tls_load_size]{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00};
    if (std::memcmp(load, original, sizeof(original)) == 0)
        return 0;
    if (load[0] != 0xE8 || load[5] != 0x0F || load[6] != 0x1F || load[7] != 0x40 || load[8] != 0x00)
        return -1;
    int32_t rel = 0;
    std::memcpy(&rel, load + 1, sizeof(rel));
    out_thunk = at + 5u + static_cast<uintptr_t>(static_cast<intptr_t>(rel));
    return 1;
}

int32_t decode_title_tls_thunk(const uint8_t* thunk) noexcept
{
    if (!thunk)
        return -1;
    constexpr uint8_t head[12]{0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x80};
    if (std::memcmp(thunk, head, sizeof(head)) != 0 || thunk[16] != 0xC3)
        return -1;
    uint32_t disp = 0u;
    std::memcpy(&disp, thunk + sizeof(head), sizeof(disp));
    if (disp % 8u != 0u || disp / 8u >= 128u)
        return -1;
    return static_cast<int32_t>(disp / 8u);
}

int32_t classify_title_tls_load(const uint8_t* load, uintptr_t at,
                                const uint8_t* thunk_bytes) noexcept
{
    if (!load)
        return kTitleTlsUnread;
    uintptr_t thunk = 0u;
    // Address 0 is not a thunk. Anything that is not a real redirect keeps the
    // PE `_tls_index`.
    if (decode_title_tls_load(load, at, thunk) != 1 || thunk == 0u)
        return kTitleTlsNotRedirect;
    // The call was rewritten, but the thunk page was not readable yet. The
    // caller must look again; treating that as "not a redirect" would keep
    // the zeroed PE index and refuse every later spawn.
    if (!thunk_bytes)
        return kTitleTlsUnread;
    const int32_t slot = decode_title_tls_thunk(thunk_bytes);
    return slot >= 0 ? slot : kTitleTlsNotRedirect;
}

void collect_ped_tasks(PedSpawnNative& native) noexcept
{
    if (!native.pending.load(std::memory_order_acquire) || !native.thread_ready ||
        !native.thread_ready() || !native.collector || !native.finished || !native.unpin_task)
        return;
    const auto owner = native.collector();
    if (!owner)
        return;
    for (auto& holder : native.holders) {
        if (holder.collector != owner || !native.finished(owner, holder.words[0]))
            continue;
        // The title's holder destructor takes the thread lock, reads the GC
        // flag and releases the handle through the collector's own table.
        PinCall call{native.unpin_task, holder.words.data(), nullptr};
        const auto report = invoke_guarded(pin_thunk, &call);
        if (report.faulted) {
            // A fault after release is ambiguous. Never free that handle twice.
            holder.collector = 0u;
            native.pending.fetch_sub(1u, std::memory_order_release);
            native.disabled.store(true, std::memory_order_release);
            if (native.on_fault)
                native.on_fault("unpin_task", reinterpret_cast<const void*>(native.unpin_task), report);
            return;
        }
        holder = {};
        native.pending.fetch_sub(1u, std::memory_order_release);
    }
}

vise_status_t ped_spawn_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<PedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    const bool use_variant_path =
        (native.natives != nullptr && native.find_ped_task_token != nullptr);
    if (!native.game.request_model || (!use_variant_path && !native.game.create_ped))
        return VISE_ERR_INTERNAL;
    if (ctx.arg_count < ped_spawn_native_args)
        return VISE_ERR_INVALID_ARG;

    uint64_t model = ctx.arg_u64(0);
    const uint64_t pos_lo = ctx.arg_u64(1);
    const uint64_t pos_hi = ctx.arg_u64(2);
    const float heading = ctx.arg_f32(3);
    const float x = pos_x(pos_lo);
    const float y = pos_y(pos_lo);
    const float z = pos_z(pos_hi);
    if (model == 0u || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(heading)) {
        return VISE_ERR_INVALID_ARG;
    }
    // The game's validator refuses these coordinates, so report the refusal
    // without submitting a call the game would ignore.
    if (std::fabs(x) >= kSpawnCoordLimit || std::fabs(y) >= kSpawnCoordLimit) {
        ctx.set_return_i32(0);
        return VISE_OK;
    }

    if (native.interceptor) {
        SpawnRequest req{};
        req.kind = SpawnKind::ped;
        req.source = SpawnSource::vise_native;
        req.model_hash = model;
        req.x = x;
        req.y = y;
        req.z = z;
        req.heading = heading;
        const SpawnDecision decision = native.interceptor->evaluate(req);
        if (decision.action == SpawnAction::block) {
            ctx.set_return_i32(0);
            return VISE_OK;
        }
        if (decision.action == SpawnAction::replace && decision.model_hash != 0u) {
            model = decision.model_hash;
        }
    }

    collect_ped_tasks(native);
    if (native.stopping.load(std::memory_order_acquire) || native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    const auto owner = native.collector ? native.collector() : 0u;
    if (native.unpin_task && (!native.finished || !native.pin_task))
        return VISE_ERR_UNAVAILABLE;
    // Refuse the request before dispatch if every holder is still in use
    // (when collector tracking is active); if collector lookup fell back to 0,
    // recycle the oldest untracked holder so spawns remain available.
    PedSpawnNative::Holder* free_holder = nullptr;
    for (auto& holder : native.holders) {
        if (!holder.words[0]) {
            free_holder = &holder;
            break;
        }
    }
    if (!free_holder && owner == 0u) {
        for (auto& holder : native.holders) {
            if (holder.collector == 0u) {
                holder = {};
                free_holder = &holder;
                break;
            }
        }
    }
    if (!free_holder) {
        ctx.set_return_i32(0);
        return VISE_OK;
    }

    // Suppress nested game-hook evaluation while submitting the already-evaluated spawn.
    SpawnInterceptor::ScopedBypass game_hook_bypass;

    // Ask streaming to bring the model in. A model that is not ready yet can
    // still be spawned; the game finishes the request on its own.
    uint64_t request_args[1]{model};
    if (!call_handler(native, "request_model", native.game.request_model,
                      request_args, 1u, nullptr)) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }

    // Production path: go through the game's native dispatcher with the variant
    // native and the current script program's ped task token. The direct
    // handler below is kept for the offline tests; it returns a small task
    // handle, not the pinned task object the variant returns.
    if (native.natives && native.find_ped_task_token) {
        const uint32_t token = native.find_ped_task_token();
        if (token == 0u) {
            // No task token means the dispatcher cannot bind the spawn; refuse
            // it instead of submitting a call that corrupts the script heap.
            ctx.set_return_i32(0);
            return VISE_OK;
        }
        NativeCallContext inner{};
        inner.push_u64(model);
        inner.push_u64(pos_lo);
        inner.push_u64(pos_hi);
        inner.push_f32(heading);
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(0u);
        inner.push_u64(static_cast<uint64_t>(static_cast<uint32_t>(-15793149)));
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(0u);
        inner.push_u64(static_cast<uint64_t>(token));
        const vise_status_t status =
            native.natives->invoke(kCreatePedOutfitVariantHash, inner);
        if (status != VISE_OK) {
            ctx.set_return_i32(0);
            return VISE_OK;
        }
        const uint64_t task = inner.return_count != 0u ? inner.returns[0] : 0u;
        if (task >= 0x10000u &&
            !pin_task_guarded(native, *free_holder, owner,
                              reinterpret_cast<void*>(static_cast<uintptr_t>(task)))) {
            native.disabled.store(true, std::memory_order_release);
            return VISE_ERR_INTERNAL;
        }
        ctx.set_return_i32(task != 0u ? 1 : 0);
        return VISE_OK;
    }

    // PED::_CREATE_PED_OUTFIT (13 cells), the same call vise-menu's async
    // spawner makes. The padded cell and the zero resource id are required.
    uint64_t create_args[13]{};
    create_args[0] = model;
    create_args[1] = pos_lo;
    create_args[2] = pos_hi;
    create_args[3] = static_cast<uint64_t>(
        std::bit_cast<uint32_t>(heading));
    create_args[4] = 0u; // bRegisterAsNetworkObject
    create_args[5] = 0u; // bScriptHostPed
    create_args[6] = 0u; // unread padding
    create_args[7] = 0u; // outfit spec, low
    create_args[8] = 0u; // outfit spec, high
    create_args[9] = 1u; // apply ground height offset
    create_args[10] = 0u; // optional meta tags
    create_args[11] = 0u; // callback handle
    create_args[12] = 0u; // script resource id: 0, never -1

    uint64_t task = 0u;
    if (!call_handler(native, "create_ped", native.game.create_ped,
                      create_args, 13u, &task)) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }
    // The task object must stay reachable until the game finishes the spawn;
    // dropping it was the crash (the collector freed it under the async
    // spawn). Pin it like the title's own menu does.
    if (task != 0u && !pin_task_guarded(native, *free_holder, owner,
                                        reinterpret_cast<void*>(static_cast<uintptr_t>(task)))) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }

    // _CREATE_PED_OUTFIT returns its u64 async task handle; zero means no
    // request was queued, which the header reports as 0.
    ctx.set_return_i32(task != 0u ? 1 : 0);
    return VISE_OK;
}

} // namespace vise::core
