#include <vise/core_config.hpp>
#include <vise/frame_gen_compat.hpp>

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_config_parsing()
{
    {
        const auto res = vise::core::parse_core_config("");
        CHECK(res.ok);
        CHECK(res.config.frame_gen_compat == vise::core::FrameGenCompatMode::automatic);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nframe_gen_compat = safe\n");
        CHECK(res.ok);
        CHECK(res.config.frame_gen_compat == vise::core::FrameGenCompatMode::safe);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nframe_gen_compat = off\n");
        CHECK(res.ok);
        CHECK(res.config.frame_gen_compat == vise::core::FrameGenCompatMode::off);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nframe_gen_compat = automatic\n");
        CHECK(res.ok);
        CHECK(res.config.frame_gen_compat == vise::core::FrameGenCompatMode::automatic);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nframe_gen_compat = bogus\n");
        CHECK(!res.ok);
    }
}

void test_install_decisions()
{
    using namespace vise::core;

    // The distributed bridge is preloaded on a clean install. Its forwarding
    // callback alone must not override auto's no-probe decision on VODKA 0.8.1.
    FrameGenSignals standby{};
    standby.host_is_vodka_runner = true;
    standby.in_process_overlay_required = frame_gen_overlay_required(false, 1u, 1u, 0u);
    CHECK(!standby.in_process_overlay_required);
    CHECK(decide_frame_gen_install(standby) == FrameGenInstallDecision::skip_shared_vtable);
    CHECK(!frame_gen_overlay_required(false, 0u, 0u, 0u));
    CHECK(frame_gen_overlay_required(true, 1u, 1u, 0u));
    CHECK(frame_gen_overlay_required(false, 2u, 1u, 0u));
    CHECK(frame_gen_overlay_required(false, 1u, 1u, 1u));

    // Pure VISE + VISE Menu on VODKA (no ViceHook/HUD consumer): skip raw vtable so Frame Gen works.
    {
        FrameGenSignals s{};
        s.mode = FrameGenCompatMode::automatic;
        s.host_is_vodka_runner = true;
        s.in_process_overlay_required = false;
        CHECK(decide_frame_gen_install(s) == FrameGenInstallDecision::skip_shared_vtable);
    }
    // VODKA / Bogdy WITH Kerosene (ViceHook attached): auto keeps DX12 hook so Kerosene stays visible.
    {
        FrameGenSignals s{};
        s.mode = FrameGenCompatMode::automatic;
        s.module_beside_host = true;
        s.in_process_overlay_required = true;
        CHECK(decide_frame_gen_install(s) == FrameGenInstallDecision::hook_shared_vtable);
    }
    // Explicit safe mode skips shared vtable even when ViceHook is loaded.
    {
        FrameGenSignals s{};
        s.mode = FrameGenCompatMode::safe;
        s.in_process_overlay_required = true;
        CHECK(decide_frame_gen_install(s) == FrameGenInstallDecision::skip_shared_vtable);
    }
    // Explicit off mode always hooks shared vtable.
    {
        FrameGenSignals s{};
        s.mode = FrameGenCompatMode::off;
        s.host_is_vodka_runner = true;
        s.module_loaded = true;
        CHECK(decide_frame_gen_install(s) == FrameGenInstallDecision::hook_shared_vtable);
    }
}

void test_module_and_slot_classification()
{
    using namespace vise::core;

    CHECK(frame_gen_module_kind("C:\\game\\sl.interposer.dll") ==
          FrameGenModuleKind::streamline_interposer);
    CHECK(frame_gen_module_kind("nvngx_dlssg.dll") == FrameGenModuleKind::dlss_frame_gen);
    CHECK(frame_gen_module_kind("nvngx_dlss.dll") == FrameGenModuleKind::none);
    CHECK(frame_gen_module_kind("amd_fidelityfx_dx12.dll") == FrameGenModuleKind::fsr_frame_gen);
    CHECK(frame_gen_module_kind("libxess_fg.dll") == FrameGenModuleKind::xess_frame_gen);

    CHECK(frame_gen_host_is_vodka_runner("C:\\runners\\vodka.exe"));
    CHECK(frame_gen_host_is_vodka_runner("vodka-0.7.7.exe"));
    CHECK(!frame_gen_host_is_vodka_runner("vodka-launcher.exe"));
    CHECK(!frame_gen_host_is_vodka_runner("victory-amd.exe"));

    // In safe-skip mode, raw dxgi/d3d12 slots are refused while Streamline proxy slots are allowed.
    CHECK(!frame_gen_may_patch_slot(FrameGenInstallDecision::skip_shared_vtable,
                                    FrameGenSlotId::present, Dx12CodeModule::dxgi,
                                    Dx12CodeModule::dxgi));
    CHECK(frame_gen_may_patch_slot(FrameGenInstallDecision::skip_shared_vtable,
                                   FrameGenSlotId::present, Dx12CodeModule::streamline_proxy,
                                   Dx12CodeModule::streamline_proxy));
    CHECK(!frame_gen_may_patch_slot(FrameGenInstallDecision::skip_shared_vtable,
                                    FrameGenSlotId::execute, Dx12CodeModule::d3d12,
                                    Dx12CodeModule::d3d12));
}

} // namespace

int main()
{
    test_config_parsing();
    test_install_decisions();
    test_module_and_slot_classification();
    if (g_failures != 0) {
        std::fprintf(stderr, "frame_gen_compat_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("frame_gen_compat_tests: PASS\n");
    return EXIT_SUCCESS;
}
