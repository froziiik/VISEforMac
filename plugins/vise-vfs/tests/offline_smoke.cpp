#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <vise/offline_core.hpp>
#include <vise.hpp>
#include <vise_startup_vfs.h>

#include <cstdio>
#include <string_view>

namespace {

struct SmokeLogState {
    int saw_scan = 0;
    int saw_stream_scan = 0;
    int saw_defer = 0;
    int saw_stream_defer = 0;
    int saw_unload = 0;
};

void smoke_log(void* ctx, vise_log_level_t /*level*/, vise_str_view_t message) noexcept {
    auto* st = static_cast<SmokeLogState*>(ctx);
    const std::string_view text = message.data ? vise::view(message) : std::string_view{};
    if (text.find("[vise-vfs] initial scan") != std::string_view::npos) {
        ++st->saw_scan;
    }
    if (text.find("[vise-vfs] initial stream scan") != std::string_view::npos) {
        ++st->saw_stream_scan;
    }
    if (text.find("[vise-vfs] deferring fiDevice hook") != std::string_view::npos ||
        text.find("[vise-vfs] standby: 0 loose overrides") != std::string_view::npos) {
        ++st->saw_defer;
    }
    if (text.find("[vise-vfs] deferring stream hook") != std::string_view::npos ||
        text.find("[vise-vfs] standby: 0 stream assets") != std::string_view::npos) {
        ++st->saw_stream_defer;
    }
    if (text.find("[vise-vfs] unloaded cleanly") != std::string_view::npos) {
        ++st->saw_unload;
    }
    if (!text.empty()) {
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
    }
}

int fail(const char* reason) {
    std::fprintf(stderr, "vise_vfs_offline_smoke FAIL: %s\n", reason);
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argv[1] == nullptr || argv[1][0] == '\0') {
        return fail("missing path to vise-vfs.asi");
    }

    HMODULE mod = LoadLibraryA(argv[1]);
    if (mod == nullptr) {
        return fail("LoadLibraryA failed for vise-vfs.asi");
    }

    auto entry = reinterpret_cast<vise_plugin_entry_fn>(
        GetProcAddress(mod, "vise_plugin_init"));
    auto shutdown = reinterpret_cast<vise_plugin_shutdown_fn>(
        GetProcAddress(mod, "vise_plugin_shutdown"));
    if (entry == nullptr || shutdown == nullptr) {
        FreeLibrary(mod);
        return fail("missing vise_plugin_init or vise_plugin_shutdown export");
    }

    auto ready = reinterpret_cast<vise_vfs_filesystem_ready_fn>(
        GetProcAddress(mod, "vise_vfs_on_filesystem_ready_v1"));
    auto query = reinterpret_cast<vise_vfs_startup_query_fn>(
        GetProcAddress(mod, VISE_VFS_STARTUP_QUERY_V1));
    if (vise_vfs_discover_startup_v1(nullptr) != nullptr ||
        vise_vfs_discover_startup_v1(query) != ready) {
        FreeLibrary(mod);
        return fail("startup ABI discovery or legacy compatibility");
    }
    if (ready == nullptr || ready() != VISE_VFS_NO_RUNTIME) {
        FreeLibrary(mod);
        return fail("early notification before plugin startup");
    }

    SmokeLogState logs{};
    {
        vise::offline::Core core(&smoke_log, &logs, false);
        vise::offline::Core::Plugin session(core);

        if (session.start(entry, shutdown) != VISE_OK) {
            FreeLibrary(mod);
            return fail("plugin start returned non-OK status");
        }
        if (session.info() == nullptr || vise::view(session.info()->name) != "vise-vfs") {
            session.stop();
            FreeLibrary(mod);
            return fail("unexpected plugin metadata name");
        }

        const auto result = ready();
        if ((result != VISE_VFS_NO_OVERRIDES && result != VISE_VFS_UNAVAILABLE) ||
            ready() != result) {
            session.stop();
            FreeLibrary(mod);
            return fail("unexpected offline filesystem ready result");
        }

        for (int i = 0; i < 65; ++i) {
            if (core.dispatch(1.0 / 60.0) != VISE_OK) {
                session.stop();
                FreeLibrary(mod);
                return fail("core.dispatch failed during offline tick");
            }
            if (session.faulted()) {
                session.stop();
                FreeLibrary(mod);
                return fail("plugin faulted during offline tick");
            }
        }

        session.stop();
        if (ready() != VISE_VFS_NO_RUNTIME) {
            FreeLibrary(mod);
            return fail("notification after shutdown");
        }
    }

    FreeLibrary(mod);

    if (logs.saw_scan != 1) {
        return fail("expected initial scan log");
    }
    if (logs.saw_stream_scan != 1) {
        return fail("expected initial stream scan log");
    }
    if (logs.saw_defer != 1) {
        return fail("expected deferred hook log in offline host");
    }
    if (logs.saw_stream_defer != 1) {
        return fail("expected deferred stream hook log in offline host");
    }
    if (logs.saw_unload != 1) {
        return fail("expected clean shutdown log");
    }

    std::puts("vise_vfs_offline_smoke PASS");
    return 0;
}
