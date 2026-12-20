#include "../src/engine_audio.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <unordered_set>
#include <vector>

// Offline unit tests for RPM pitch/crossfade math and audio bank / engine bind
// native marshaling. Zero XAudio2 device required.

namespace {

int g_failures = 0;

void check_impl(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [engine_audio_tests.cpp:%d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_impl(static_cast<bool>(expr), #expr, __LINE__)

bool near_to(double a, double b, double eps = 0.002)
{
    return std::fabs(a - b) <= eps;
}

void test_band_validation()
{
    using vise::luau::validate_engine_bands;

    CHECK(!validate_engine_bands({}));
    CHECK(validate_engine_bands(std::array<float, 1>{3000.0f}));
    CHECK(validate_engine_bands(std::array<float, 2>{800.0f, 5000.0f}));
    CHECK(validate_engine_bands(std::array<float, 3>{800.0f, 3500.0f, 7000.0f}));
    CHECK(validate_engine_bands(std::array<float, 4>{700.0f, 2200.0f, 4500.0f, 7500.0f}));
    CHECK(!validate_engine_bands(std::array<float, 5>{700.0f, 2000.0f, 3500.0f, 5000.0f, 7500.0f}));

    // Non-ascending, duplicate, non-positive, and non-finite bands rejected.
    CHECK(!validate_engine_bands(std::array<float, 2>{3500.0f, 800.0f}));
    CHECK(!validate_engine_bands(std::array<float, 2>{3500.0f, 3500.0f}));
    CHECK(!validate_engine_bands(std::array<float, 2>{0.0f, 3500.0f}));
    CHECK(!validate_engine_bands(std::array<float, 2>{-500.0f, 3500.0f}));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(!validate_engine_bands(std::array<float, 2>{800.0f, nan}));
    CHECK(!validate_engine_bands(std::array<float, 2>{800.0f, inf}));
}

void test_pitch_and_throttle_curves()
{
    using vise::luau::compute_engine_pitch;
    using vise::luau::compute_throttle_scale;

    CHECK(near_to(compute_engine_pitch(4000.0f, 4000.0f), 1.0));
    CHECK(near_to(compute_engine_pitch(2000.0f, 4000.0f), 0.5));
    CHECK(near_to(compute_engine_pitch(500.0f, 4000.0f), 0.5));   // clamped at floor
    CHECK(near_to(compute_engine_pitch(10000.0f, 4000.0f), 2.5)); // clamped at ceiling
    CHECK(near_to(compute_engine_pitch(20000.0f, 4000.0f), 2.5));
    CHECK(near_to(compute_engine_pitch(0.0f, 4000.0f), 0.5));
    CHECK(near_to(compute_engine_pitch(-1.0f, 4000.0f), 0.5));
    CHECK(near_to(compute_engine_pitch(4000.0f, 0.0f), 0.5));

    // Off-throttle preserves 25% presence so lift-off never hard-cuts.
    CHECK(near_to(compute_throttle_scale(0.0f), 0.25));
    CHECK(near_to(compute_throttle_scale(0.5f), 0.625));
    CHECK(near_to(compute_throttle_scale(1.0f), 1.0));
    CHECK(near_to(compute_throttle_scale(-5.0f), 0.25));
    CHECK(near_to(compute_throttle_scale(5.0f), 1.0));
    CHECK(near_to(compute_throttle_scale(std::numeric_limits<float>::quiet_NaN()), 0.25));
}

void test_rpm_sweep_crossfade_sequence()
{
    using vise::luau::compute_engine_mix;
    using vise::luau::EngineBandMix;

    const std::array<float, 3> bands = {800.0f, 3500.0f, 7000.0f};
    std::array<EngineBandMix, 3> mix{};

    // Engine off / invalid vehicle (-1) silences every band.
    CHECK(compute_engine_mix(bands, -1.0f, 1.0f, 0.0f, mix) == 3u);
    CHECK(mix[0].gain == 0.0f && mix[1].gain == 0.0f && mix[2].gain == 0.0f);

    // At idle band (800 RPM) off-throttle: band 0 holds full 0.25 idle presence, pitch 1.0.
    CHECK(compute_engine_mix(bands, 800.0f, 0.0f, 0.0f, mix) == 3u);
    CHECK(near_to(mix[0].gain, 0.25) && mix[1].gain == 0.0f && mix[2].gain == 0.0f);
    CHECK(near_to(mix[0].pitch, 1.0));

    // Midpoint between 800 and 3500 (2150 RPM) at full throttle: equal-power crossfade.
    CHECK(compute_engine_mix(bands, 2150.0f, 1.0f, 0.0f, mix) == 3u);
    CHECK(near_to(mix[0].gain, 0.7071) && near_to(mix[1].gain, 0.7071) && mix[2].gain == 0.0f);
    CHECK(near_to(mix[0].gain * mix[0].gain + mix[1].gain * mix[1].gain, 1.0));
    CHECK(mix[0].pitch > 1.0f && mix[1].pitch < 1.0f);

    // At mid band (3500 RPM): band 1 solo at pitch 1.0.
    CHECK(compute_engine_mix(bands, 3500.0f, 1.0f, 0.0f, mix) == 3u);
    CHECK(near_to(mix[0].gain, 0.0) && near_to(mix[1].gain, 1.0) && near_to(mix[2].gain, 0.0));
    CHECK(near_to(mix[1].pitch, 1.0));

    // Sweep monotonically from 800 to 7000 RPM and verify constant total power at full throttle.
    float prev_mid_to_high_ratio = -1.0f;
    for (float rpm = 3500.0f; rpm <= 7000.0f; rpm += 250.0f) {
        CHECK(compute_engine_mix(bands, rpm, 1.0f, 0.0f, mix) == 3u);
        const double power = static_cast<double>(mix[0].gain) * mix[0].gain +
                             static_cast<double>(mix[1].gain) * mix[1].gain +
                             static_cast<double>(mix[2].gain) * mix[2].gain;
        CHECK(near_to(power, 1.0));
        CHECK(mix[2].gain >= prev_mid_to_high_ratio - 1e-5f);
        prev_mid_to_high_ratio = mix[2].gain;
    }

    // Above redline (8400 RPM): band 2 solo, pitched up to 8400 / 7000 = 1.2.
    CHECK(compute_engine_mix(bands, 8400.0f, 1.0f, 0.0f, mix) == 3u);
    CHECK(mix[0].gain == 0.0f && mix[1].gain == 0.0f && near_to(mix[2].gain, 1.0));
    CHECK(near_to(mix[2].pitch, 1.2));

    // Explicit ref_rpm override (4000): all bands share clamp(rpm / 4000, 0.5, 2.5).
    CHECK(compute_engine_mix(bands, 6000.0f, 1.0f, 4000.0f, mix) == 3u);
    CHECK(near_to(mix[0].pitch, 1.5) && near_to(mix[1].pitch, 1.5) && near_to(mix[2].pitch, 1.5));

    // Single-band loop works cleanly.
    const std::array<float, 1> single = {3000.0f};
    std::array<EngineBandMix, 1> single_mix{};
    CHECK(compute_engine_mix(single, 4500.0f, 0.5f, 0.0f, single_mix) == 1u);
    CHECK(near_to(single_mix[0].gain, 0.625) && near_to(single_mix[0].pitch, 1.5));
}

struct MockAudioHost {
    std::unordered_set<std::uint32_t> loaded_banks;
    std::vector<std::uint32_t> register_calls;
    std::vector<std::uint32_t> unregister_calls;
    float rpm = 2400.0f;
    float throttle = 0.75f;
    vise::Vec3 pos{10.0f, 20.0f, 3.0f};
    int rpm_queries = 0;
    int throttle_queries = 0;
    int coord_queries = 0;
};

vise_status_t VISE_CALL mock_query_capability(void*, vise_str_view_t name, int32_t* out_present)
{
    if (out_present == nullptr)
        return VISE_ERR_INVALID_ARG;
    *out_present = (vise::view(name) == "natives") ? 1 : 0;
    return VISE_OK;
}

vise_status_t VISE_CALL mock_invoke_native(void* ctx, uint64_t hash, vise_native_ctx_v1* native_ctx)
{
    auto* mock = static_cast<MockAudioHost*>(ctx);
    if (mock == nullptr || native_ctx == nullptr)
        return VISE_ERR_INVALID_ARG;

    if (hash == vise::luau::kNativeRegisterScriptAudioBank) {
        const auto bank = static_cast<std::uint32_t>(native_ctx->args[0]);
        mock->register_calls.push_back(bank);
        mock->loaded_banks.insert(bank);
        native_ctx->returns[0] = 1u;
        native_ctx->return_count = 1u;
        return VISE_OK;
    }
    if (hash == vise::luau::kNativeIsScriptAudioBankLoaded) {
        const auto bank = static_cast<std::uint32_t>(native_ctx->args[0]);
        native_ctx->returns[0] = mock->loaded_banks.contains(bank) ? 1u : 0u;
        native_ctx->return_count = 1u;
        return VISE_OK;
    }
    if (hash == vise::luau::kNativeUnregisterScriptAudioBank) {
        const auto bank = static_cast<std::uint32_t>(native_ctx->args[0]);
        mock->unregister_calls.push_back(bank);
        mock->loaded_banks.erase(bank);
        native_ctx->return_count = 0u;
        return VISE_OK;
    }
    if (hash == vise::luau::kNativeGetVehicleEnveffScale) {
        ++mock->rpm_queries;
        native_ctx->returns[0] = std::bit_cast<std::uint32_t>(mock->rpm);
        native_ctx->return_count = 1u;
        return VISE_OK;
    }
    if (hash == vise::luau::kNativeGetControlNormal) {
        ++mock->throttle_queries;
        native_ctx->returns[0] = std::bit_cast<std::uint32_t>(mock->throttle);
        native_ctx->return_count = 1u;
        return VISE_OK;
    }
    if (hash == vise::luau::kNativeGetEntityCoords) {
        ++mock->coord_queries;
        const std::uint32_t bx = std::bit_cast<std::uint32_t>(mock->pos.x);
        const std::uint32_t by = std::bit_cast<std::uint32_t>(mock->pos.y);
        const std::uint32_t bz = std::bit_cast<std::uint32_t>(mock->pos.z);
        native_ctx->returns[0] = static_cast<std::uint64_t>(bx) | (static_cast<std::uint64_t>(by) << 32u);
        native_ctx->returns[1] = static_cast<std::uint64_t>(bz);
        native_ctx->return_count = 2u;
        return VISE_OK;
    }
    return VISE_ERR_NOT_FOUND;
}

void test_native_bank_and_telemetry_helpers()
{
    MockAudioHost mock;
    vise_host_api_v1 api{};
    api.size = sizeof(api);
    api.abi_major = VISE_ABI_MAJOR;
    api.abi_minor = VISE_ABI_MINOR;
    api.ctx = &mock;
    api.query_capability = &mock_query_capability;
    api.invoke_native = &mock_invoke_native;
    vise::Host host(&api);

    vise::luau::EngineAudioScriptState state;
    constexpr std::uint32_t kBank = 0x12345678u;

    CHECK(!vise::luau::engine_audio_bank_loaded(host, kBank));
    CHECK(vise::luau::engine_audio_bank_register(host, state, kBank));
    CHECK(vise::luau::engine_audio_bank_loaded(host, kBank));
    CHECK(state.owned_banks.size() == 1u && state.owned_banks[0] == kBank);

    float rpm = 0.0f;
    CHECK(vise::luau::native_get_vehicle_rpm(host, vise::NativeHandle{42u, 0u}, rpm));
    CHECK(near_to(rpm, 2400.0));

    float throttle = 0.0f;
    CHECK(vise::luau::native_get_control_normal(host, 0, 0xCAFEBABEu, throttle));
    CHECK(near_to(throttle, 0.75));

    vise::Vec3 coords{};
    CHECK(vise::luau::native_get_entity_coords(host, vise::NativeHandle{42u, 0u}, coords));
    CHECK(near_to(coords.x, 10.0) && near_to(coords.y, 20.0) && near_to(coords.z, 3.0));

    // Unload release automatically unregisters script-owned banks.
    int dummy_owner = 0;
    vise::luau::engine_audio_release(&dummy_owner, host, state);
    CHECK(state.owned_banks.empty());
    CHECK(mock.unregister_calls.size() == 1u && mock.unregister_calls[0] == kBank);
    CHECK(!vise::luau::engine_audio_bank_loaded(host, kBank));
}

} // namespace

int main()
{
    test_band_validation();
    test_pitch_and_throttle_curves();
    test_rpm_sweep_crossfade_sequence();
    test_native_bank_and_telemetry_helpers();
    if (g_failures != 0) {
        std::fprintf(stderr, "engine_audio_tests: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("engine_audio_tests: all checks passed");
    return 0;
}
