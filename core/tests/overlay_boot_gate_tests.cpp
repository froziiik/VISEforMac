#include <vise/core_config.hpp>
#include <vise/overlay_boot_gate.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

using vise::core::CoreConfig;
using vise::core::OverlayBootObservation;
using vise::core::OverlayBootPolicy;
using vise::core::OverlayProbeAction;
using vise::core::evaluate_overlay_probe;
using vise::core::overlay_device_failure_is_transient;
using vise::core::overlay_hr_device_hung;
using vise::core::overlay_hr_device_removed;
using vise::core::overlay_hr_device_reset;
using vise::core::overlay_hr_out_of_memory;
using vise::core::overlay_init_delay_default_ms;
using vise::core::parse_core_config;

#define CHECK(expr)                                                             \
    do {                                                                        \
        if (!(expr)) {                                                          \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr);     \
            return 1;                                                           \
        }                                                                       \
    } while (false)

OverlayBootObservation ready_obs() noexcept
{
    OverlayBootObservation obs{};
    obs.image_attached = true;
    obs.runtime_active = true;
    obs.script_ticks = 1u;
    obs.ms_since_first_script_tick = overlay_init_delay_default_ms;
    obs.graphics_runtime_ready = true;
    obs.peer_install_pending = false;
    return obs;
}

int test_defaults_and_ini_knobs()
{
    const auto defaults = parse_core_config("");
    CHECK(defaults.ok);
    CHECK(defaults.config.enable_overlay);
    CHECK(defaults.config.overlay_defer_until_ready);
    CHECK(defaults.config.overlay_init_delay_ms == overlay_init_delay_default_ms);

    const auto aliased = parse_core_config("overlay_enabled = false\n");
    CHECK(aliased.ok);
    CHECK(!aliased.config.enable_overlay);
    CHECK(aliased.config.overlay_defer_until_ready);

    const auto last_wins = parse_core_config(
        "enable_overlay = false\noverlay_enabled = true\n");
    CHECK(last_wins.ok);
    CHECK(last_wins.config.enable_overlay);

    const auto defer_off = parse_core_config(
        "overlay_defer_until_ready = 0\noverlay_init_delay_ms = 0\n");
    CHECK(defer_off.ok);
    CHECK(!defer_off.config.overlay_defer_until_ready);
    CHECK(defer_off.config.overlay_init_delay_ms == 0u);

    const auto delay_max = parse_core_config("overlay_init_delay_ms = 120000\n");
    CHECK(delay_max.ok);
    CHECK(delay_max.config.overlay_init_delay_ms == 120000u);

    const auto delay_case = parse_core_config("Overlay_Defer_Until_Ready = false\n");
    CHECK(delay_case.ok);
    CHECK(!delay_case.config.overlay_defer_until_ready);

    for (std::string_view bad : {
             "overlay_defer_until_ready = yes",
             "overlay_defer_until_ready = 2",
             "overlay_enabled = on",
             "overlay_init_delay_ms = -1",
             "overlay_init_delay_ms = 120001",
             "overlay_init_delay_ms = 2s",
             "overlay_init_delay_ms =",
         }) {
        const auto result = parse_core_config(bad);
        CHECK(!result.ok);
        CHECK(!result.error.empty());
        CHECK(result.config.overlay_defer_until_ready);
        CHECK(result.config.overlay_init_delay_ms == overlay_init_delay_default_ms);
        CHECK(result.config.enable_overlay);
    }
    return 0;
}

int test_probe_stays_closed_through_shader_compile()
{
    OverlayBootPolicy policy{};
    CHECK(policy.defer_until_ready);
    CHECK(policy.init_delay_ms == overlay_init_delay_default_ms);

    // VODKA frame 3: D3D12Core is loaded and a window is visible, but no
    // script tick has run. The 0.8.0 readiness check would probe here.
    OverlayBootObservation booting{};
    booting.graphics_runtime_ready = true;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);

    booting.image_attached = true;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);

    booting.runtime_active = true;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);

    // 30-90s of boot pipeline compilation. Still zero ticks, so still no device.
    for (int second = 0; second < 90; ++second) {
        (void)second;
        CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);
    }

    booting.script_ticks = 1u;
    booting.ms_since_first_script_tick = 0u;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);

    booting.ms_since_first_script_tick =
        static_cast<std::uint64_t>(overlay_init_delay_default_ms) - 1u;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);

    booting.ms_since_first_script_tick = overlay_init_delay_default_ms;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::probe);

    // A peer (vise-menu) still installing keeps the core from creating a second device.
    booting.peer_install_pending = true;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);
    booting.peer_install_pending = false;

    booting.graphics_runtime_ready = false;
    CHECK(evaluate_overlay_probe(policy, booting) == OverlayProbeAction::wait);
    return 0;
}

int test_escape_hatch_and_zero_delay()
{
    OverlayBootPolicy early{};
    early.defer_until_ready = false;
    early.init_delay_ms = 5000u;

    OverlayBootObservation graphics_only{};
    graphics_only.graphics_runtime_ready = true;
    CHECK(evaluate_overlay_probe(early, graphics_only) == OverlayProbeAction::probe);

    graphics_only.graphics_runtime_ready = false;
    graphics_only.script_ticks = 4u;
    graphics_only.image_attached = true;
    graphics_only.runtime_active = true;
    CHECK(evaluate_overlay_probe(early, graphics_only) == OverlayProbeAction::wait);

    OverlayBootPolicy immediate{};
    immediate.defer_until_ready = true;
    immediate.init_delay_ms = 0u;
    OverlayBootObservation ticked = ready_obs();
    ticked.ms_since_first_script_tick = 0u;
    CHECK(evaluate_overlay_probe(immediate, ticked) == OverlayProbeAction::probe);

    ticked.script_ticks = 0u;
    CHECK(evaluate_overlay_probe(immediate, ticked) == OverlayProbeAction::wait);
    return 0;
}

int test_transient_device_errors_retry()
{
    CHECK(overlay_device_failure_is_transient(overlay_hr_out_of_memory));
    CHECK(overlay_device_failure_is_transient(overlay_hr_device_removed));
    CHECK(overlay_device_failure_is_transient(overlay_hr_device_hung));
    CHECK(overlay_device_failure_is_transient(overlay_hr_device_reset));
    // Permanent hook/install failures must not spin forever.
    CHECK(!overlay_device_failure_is_transient(0u));
    CHECK(!overlay_device_failure_is_transient(0x80004005u)); // E_FAIL
    CHECK(!overlay_device_failure_is_transient(0x80070057u)); // E_INVALIDARG
    CHECK(!overlay_device_failure_is_transient(0x80004001u)); // E_NOTIMPL

    // The policy object the installer reads round-trips through CoreConfig.
    CoreConfig cfg{};
    CHECK(cfg.enable_overlay);
    CHECK(cfg.overlay_defer_until_ready);
    CHECK(cfg.overlay_init_delay_ms == overlay_init_delay_default_ms);
    return 0;
}

} // namespace

int main()
{
    if (test_defaults_and_ini_knobs() != 0)
        return 1;
    if (test_probe_stays_closed_through_shader_compile() != 0)
        return 1;
    if (test_escape_hatch_and_zero_delay() != 0)
        return 1;
    if (test_transient_device_errors_retry() != 0)
        return 1;
    return 0;
}
