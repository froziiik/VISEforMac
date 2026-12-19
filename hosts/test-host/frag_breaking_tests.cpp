// VISE::_SET_ENTITY_CAN_BREAK against a fake game: a handle resolves to an
// entity, the entity to a fragment instance, and the game's setters write the
// fragment's switch byte the way 1.0.2.1 does (+0x1B8).

#include <vise/frag_breaking.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

struct alignas(16) FakeFrag {
    unsigned char bytes[0x200]{};
};

struct FakeEntity {
    FakeFrag* frag = nullptr;
};

constexpr uint64_t kCar = 0x1111u;
constexpr uint64_t kNoFrag = 0x2222u;

FakeFrag g_frag;
FakeEntity g_car{&g_frag};
FakeEntity g_bare{nullptr};
int g_resolves = 0;

void* fake_resolve(const void* handle)
{
    ++g_resolves;
    uint64_t lo = 0u;
    std::memcpy(&lo, handle, sizeof(lo));
    if (lo == kCar)
        return &g_car;
    if (lo == kNoFrag)
        return &g_bare;
    return nullptr;
}

void* fake_frag_instance(void* entity)
{
    return static_cast<FakeEntity*>(entity)->frag;
}

// As 0x00A0AA20 / 0x0268C0F0: value bit plus its "set" bit.
void fake_disable_breaking(void* frag, bool disabled)
{
    auto& b = static_cast<FakeFrag*>(frag)->bytes[0x1B8];
    b = static_cast<unsigned char>((disabled ? 0x10u : 0u) | (b & 0xCFu) | 0x20u);
}

void fake_disable_frag_damage(void* frag, bool disabled)
{
    auto& b = static_cast<FakeFrag*>(frag)->bytes[0x1B8];
    b = static_cast<unsigned char>((disabled ? 0x40u : 0u) | (b & 0x3Fu) | 0x80u);
}

float scale_of(const FakeFrag& f)
{
    float v = 0.0f;
    std::memcpy(&v, f.bytes + frag_break_scale_offset, sizeof(v));
    return v;
}

void set_scale(FakeFrag& f, float v)
{
    std::memcpy(f.bytes + frag_break_scale_offset, &v, sizeof(v));
}

void reset(FragBreakingNative& native)
{
    g_frag = {};
    set_scale(g_frag, 0.85f);
    g_resolves = 0;
    native.game.resolve_entity = &fake_resolve;
    native.game.frag_instance = &fake_frag_instance;
    native.game.set_disable_breaking = &fake_disable_breaking;
    native.game.set_disable_frag_damage = &fake_disable_frag_damage;
}

NativeCallContext call(uint64_t lo, uint64_t hi, bool can_break)
{
    NativeCallContext ctx{};
    ctx.push_u64(lo);
    ctx.push_u64(hi);
    ctx.push_u64(can_break ? 1u : 0u);
    return ctx;
}

bool test_keeps_pieces_on_and_back()
{
    FragBreakingNative native{};
    reset(native);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    CHECK(off.return_i32() == 1);
    CHECK(g_frag.bytes[0x1B8] == 0xF0u); // both switches on, both "set" bits
    CHECK(scale_of(g_frag) == 0.0f);

    // Again: the scale it had first is still the one put back.
    NativeCallContext again = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, again) == VISE_OK);
    CHECK(scale_of(g_frag) == 0.0f);

    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(on.return_i32() == 1);
    CHECK(g_frag.bytes[0x1B8] == 0xA0u); // switches off, still set
    CHECK(scale_of(g_frag) == 0.85f);
    return true;
}

// The game's list of parts attached to a car: the car's fragment cache holds
// the first part's cache, each cache the next one and its own instance.
struct alignas(16) FakeCache {
    unsigned char bytes[0x520]{};
};

void set_ptr(unsigned char* bytes, uint32_t offset, const void* value)
{
    std::memcpy(bytes + offset, &value, sizeof(value));
}

bool test_attached_parts_too()
{
    FragBreakingNative native{};
    reset(native);
    FakeCache car{}, bar{}, plate{}, empty{};
    FakeFrag bar_frag{}, plate_frag{};
    set_scale(bar_frag, 0.5f);
    set_scale(plate_frag, 1.0f);
    set_ptr(g_frag.bytes, frag_cache_offset, &car);
    set_ptr(car.bytes, cache_first_part_offset, &bar);
    set_ptr(bar.bytes, cache_next_part_offset, &empty);
    set_ptr(bar.bytes, cache_instance_offset, &bar_frag);
    set_ptr(empty.bytes, cache_next_part_offset, &plate); // no instance: skipped
    set_ptr(plate.bytes, cache_instance_offset, &plate_frag);

    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    CHECK(off.return_i32() == 3); // the car and its two parts
    CHECK(g_frag.bytes[0x1B8] == 0xF0u && scale_of(g_frag) == 0.0f);
    CHECK(bar_frag.bytes[0x1B8] == 0xF0u && scale_of(bar_frag) == 0.0f);
    CHECK(plate_frag.bytes[0x1B8] == 0xF0u && scale_of(plate_frag) == 0.0f);

    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(on.return_i32() == 3);
    CHECK(bar_frag.bytes[0x1B8] == 0xA0u && scale_of(bar_frag) == 0.5f);
    CHECK(plate_frag.bytes[0x1B8] == 0xA0u && scale_of(plate_frag) == 1.0f);
    CHECK(scale_of(g_frag) == 0.85f);
    return true;
}

bool test_part_list_that_loops_ends()
{
    FragBreakingNative native{};
    reset(native);
    FakeCache car{}, bar{};
    FakeFrag bar_frag{};
    set_ptr(g_frag.bytes, frag_cache_offset, &car);
    set_ptr(car.bytes, cache_first_part_offset, &bar);
    set_ptr(bar.bytes, cache_next_part_offset, &bar);
    set_ptr(bar.bytes, cache_instance_offset, &bar_frag);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    CHECK(off.return_i32() == static_cast<int32_t>(frag_parts_max) + 1);
    return true;
}

// A chain of `count` parts on the car, each with its own instance at `scale`.
struct PartChain {
    static constexpr std::size_t max = 256u;
    FakeCache car{};
    FakeCache caches[max]{};
    FakeFrag frags[max]{};
    void build(std::size_t count, float scale)
    {
        car = {};
        set_ptr(g_frag.bytes, frag_cache_offset, &car);
        set_ptr(car.bytes, cache_first_part_offset, count ? &caches[0] : nullptr);
        for (std::size_t i = 0; i < count; ++i) {
            caches[i] = {};
            frags[i] = {};
            set_scale(frags[i], scale);
            set_ptr(caches[i].bytes, cache_instance_offset, &frags[i]);
            set_ptr(caches[i].bytes, cache_next_part_offset, i + 1 < count ? &caches[i + 1] : nullptr);
        }
    }
};

bool test_zero_scale_comes_back_zero()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 0.0f);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    NativeCallContext again = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, again) == VISE_OK);
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(scale_of(g_frag) == 0.0f);
    return true;
}

// Parts at the usual scale (1) need no room to be remembered: a mod that keeps
// every car the player drives together never runs out.
bool test_usual_scale_needs_no_room()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 1.0f);
    static PartChain chain;
    for (int car = 0; car < 4; ++car) {
        chain.build(200u, 1.0f);
        NativeCallContext off = call(kCar, 7u, false);
        CHECK(frag_breaking_native(&native, off) == VISE_OK);
        CHECK(off.return_i32() == 201);
        CHECK(scale_of(chain.frags[199]) == 0.0f);
    }
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(scale_of(chain.frags[0]) == 1.0f && scale_of(g_frag) == 1.0f);
    return true;
}

// More unusual scales than there is room to remember: the ones that don't fit
// are left as they are, so every scale changed can be put back.
bool test_full_table_leaves_the_rest_alone()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 1.0f);
    static PartChain chain;
    const std::size_t parts = FragBreakingNative::saved_max + 1u;
    chain.build(parts, 0.5f);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    CHECK(off.return_i32() == static_cast<int32_t>(FragBreakingNative::saved_max) + 1);
    CHECK(scale_of(chain.frags[parts - 1]) == 0.5f && chain.frags[parts - 1].bytes[0x1B8] == 0u);
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    for (std::size_t i = 0; i < parts; ++i)
        CHECK(scale_of(chain.frags[i]) == 0.5f);
    return true;
}

// The game frees an instance and makes a new one at the same address: the new
// one's scale is remembered, not the old one's.
bool test_reused_address_is_a_new_instance()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 0.5f);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    g_frag = {};
    set_scale(g_frag, 0.25f);
    NativeCallContext again = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, again) == VISE_OK);
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(scale_of(g_frag) == 0.25f);
    return true;
}

// The breaking bit was already on and the scale is not 1 or 0: that scale is
// the instance's own, so can_break true has to put it back.
bool test_already_disabled_keeps_its_scale()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 0.5f);
    g_frag.bytes[0x1B8] = 0x10u;
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    CHECK(off.return_i32() == 1);
    CHECK(scale_of(g_frag) == 0.0f);
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(scale_of(g_frag) == 0.5f);
    return true;
}

// can_break true is the first call after the game reuses the address: the old
// saved scale must not be written onto the new instance.
bool test_recycled_address_enabled_first()
{
    FragBreakingNative native{};
    reset(native);
    set_scale(g_frag, 0.5f);
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_OK);
    g_frag = {};
    set_scale(g_frag, 0.25f);
    NativeCallContext on = call(kCar, 7u, true);
    CHECK(frag_breaking_native(&native, on) == VISE_OK);
    CHECK(on.return_i32() == 1);
    CHECK(scale_of(g_frag) == 0.25f);
    CHECK(g_frag.bytes[0x1B8] == 0xA0u);
    return true;
}

bool ready_no() noexcept
{
    return false;
}

bool test_off_thread_is_unavailable()
{
    FragBreakingNative native{};
    reset(native);
    native.thread_ready = &ready_no;
    const int resolves = g_resolves;
    NativeCallContext off = call(kCar, 7u, false);
    CHECK(frag_breaking_native(&native, off) == VISE_ERR_UNAVAILABLE);
    CHECK(g_resolves == resolves);
    CHECK(g_frag.bytes[0x1B8] == 0u && scale_of(g_frag) == 0.85f);
    return true;
}

bool test_no_entity_or_no_frag()
{
    FragBreakingNative native{};
    reset(native);
    NativeCallContext none = call(0u, 0u, false);
    CHECK(frag_breaking_native(&native, none) == VISE_OK);
    CHECK(none.return_i32() == 0);
    CHECK(g_resolves == 0);

    NativeCallContext unknown = call(0x9999u, 1u, false);
    CHECK(frag_breaking_native(&native, unknown) == VISE_OK);
    CHECK(unknown.return_i32() == 0);

    NativeCallContext bare = call(kNoFrag, 1u, false);
    CHECK(frag_breaking_native(&native, bare) == VISE_OK);
    CHECK(bare.return_i32() == 0);
    CHECK(g_frag.bytes[0x1B8] == 0u && scale_of(g_frag) == 0.85f);
    return true;
}

bool test_unresolved_game_is_unavailable()
{
    FragBreakingNative native{};
    NativeCallContext ctx = call(kCar, 1u, false);
    CHECK(frag_breaking_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    reset(native);
    NativeCallContext few{};
    few.push_u64(kCar);
    CHECK(frag_breaking_native(&native, few) == VISE_ERR_INVALID_ARG);
    return true;
}

bool test_refuses_other_code()
{
    // An image whose bytes are not 1.0.2.1's: nothing resolved.
    static unsigned char image[0x4E25900]{};
    FragBreakingGame game{};
    const char* why = resolve_frag_breaking(reinterpret_cast<uintptr_t>(image), game);
    CHECK(why != nullptr);
    CHECK(game.resolve_entity == nullptr);
    CHECK(resolve_frag_breaking(0u, game) != nullptr);
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"keeps_pieces_on_and_back", test_keeps_pieces_on_and_back},
        {"attached_parts_too", test_attached_parts_too},
        {"part_list_that_loops_ends", test_part_list_that_loops_ends},
        {"zero_scale_comes_back_zero", test_zero_scale_comes_back_zero},
        {"usual_scale_needs_no_room", test_usual_scale_needs_no_room},
        {"full_table_leaves_the_rest_alone", test_full_table_leaves_the_rest_alone},
        {"reused_address_is_a_new_instance", test_reused_address_is_a_new_instance},
        {"already_disabled_keeps_its_scale", test_already_disabled_keeps_its_scale},
        {"recycled_address_enabled_first", test_recycled_address_enabled_first},
        {"off_thread_is_unavailable", test_off_thread_is_unavailable},
        {"no_entity_or_no_frag", test_no_entity_or_no_frag},
        {"unresolved_game_is_unavailable", test_unresolved_game_is_unavailable},
        {"refuses_other_code", test_refuses_other_code},
    };
    int failed = 0;
    for (const Test& t : tests) {
        const bool ok = t.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", t.name);
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
