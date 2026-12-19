#include <vise/core_config.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

using vise::core::CoreConfig;
using vise::core::GameTick;
using vise::core::load_core_config_file;
using vise::core::parse_core_config;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

class ScopedTempDir {
public:
    ScopedTempDir() = default;

    ~ScopedTempDir()
    {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    bool create(std::string_view prefix)
    {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec)
            return false;

        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128u; ++attempt) {
            const auto candidate = base / (std::string(prefix) + "-" +
                                           std::to_string(stamp) + "-" +
                                           std::to_string(attempt));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate;
                return true;
            }
            ec.clear();
        }
        return false;
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

bool write_text_file(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return out.good();
}

bool has_default_values(const CoreConfig& cfg) noexcept
{
    return cfg.tick_hz == 60u &&
           cfg.game_tick == GameTick::frame &&
           cfg.poll_interval_ms == 25u &&
           cfg.min_log_level == VISE_LOG_INFO &&
           cfg.enable_luau_watch &&
           !cfg.enable_plugin_watch &&
           cfg.enable_overlay &&
           cfg.overlay_defer_until_ready &&
           cfg.overlay_init_delay_ms == vise::core::overlay_init_delay_default_ms &&
           cfg.enable_save_blob &&
           !cfg.stop_game_watchdog &&
           cfg.profiles_dir == "profiles" &&
           cfg.plugins_dir == "plugins" &&
           cfg.scripts_dir == "scripts";
}

bool test_missing_file_returns_defaults()
{
    ScopedTempDir dir;
    CHECK(dir.create("vise-core-config"));

    const auto missing = load_core_config_file(dir.path() / "vise.ini");
    CHECK(missing.ok);
    CHECK(!missing.file_found);
    CHECK(missing.error.empty());
    CHECK(has_default_values(missing.config));

    const auto empty_parse = parse_core_config("");
    CHECK(empty_parse.ok);
    CHECK(!empty_parse.file_found);
    CHECK(empty_parse.error.empty());
    CHECK(has_default_values(empty_parse.config));

    const auto comments_only = parse_core_config("# header\n; second comment\n   \r\n");
    CHECK(comments_only.ok);
    CHECK(has_default_values(comments_only.config));

    // Passing a directory should fail cleanly.
    const auto dir_result = load_core_config_file(dir.path());
    CHECK(!dir_result.ok);
    CHECK(!dir_result.error.empty());
    return true;
}

bool test_valid_full_ini_parsing()
{
    ScopedTempDir dir;
    CHECK(dir.create("vise-core-config-full"));

    constexpr std::string_view full_ini =
        "\xEF\xBB\xBF"
        "# VISE runtime configuration\r\n"
        "; semicolon comment\r\n"
        "\r\n"
        "  [vise]  # optional section header\r\n"
        "  tick_hz = 120 ; high frequency\r\n"
        "\tpoll_interval_ms\t=\t15\t# poll interval\r\n"
        "log_level = debug\r\n"
        "enable_luau_watch = 0\r\n"
        "enable_overlay = true\r\n"
        "profiles_dir = custom/profiles\r\n"
        "plugins_dir = mods/asi\r\n"
        "scripts_dir = luau_scripts\r\n";

    const auto ini_path = dir.path() / "vise.ini";
    CHECK(write_text_file(ini_path, full_ini));

    const auto loaded = load_core_config_file(ini_path);
    CHECK(loaded.ok);
    CHECK(loaded.file_found);
    CHECK(loaded.error.empty());
    CHECK(loaded.config.tick_hz == 120u);
    CHECK(loaded.config.poll_interval_ms == 15u);
    CHECK(loaded.config.min_log_level == VISE_LOG_DEBUG);
    CHECK(!loaded.config.enable_luau_watch);
    CHECK(loaded.config.enable_overlay);
    CHECK(loaded.config.profiles_dir == "custom/profiles");
    CHECK(loaded.config.plugins_dir == "mods/asi");
    CHECK(loaded.config.scripts_dir == "luau_scripts");

    // Keys without a [vise] section header and boundary values.
    {
        const auto min_bounds = parse_core_config(
            "tick_hz = 1\n"
            "poll_interval_ms = 5\n"
            "log_level = TRACE\n"
            "enable_luau_watch = true\n");
        CHECK(min_bounds.ok);
        CHECK(min_bounds.config.tick_hz == 1u);
        CHECK(min_bounds.config.poll_interval_ms == 5u);
        CHECK(min_bounds.config.min_log_level == VISE_LOG_TRACE);
        CHECK(min_bounds.config.enable_luau_watch);
    }

    {
        const auto max_bounds = parse_core_config(
            "[VISE]\n"
            "tick_hz = 240\n"
            "poll_interval_ms = 1000\n"
            "log_level = Error\n"
            "enable_luau_watch = FALSE\n");
        CHECK(max_bounds.ok);
        CHECK(max_bounds.config.tick_hz == 240u);
        CHECK(max_bounds.config.poll_interval_ms == 1000u);
        CHECK(max_bounds.config.min_log_level == VISE_LOG_ERROR);
        CHECK(!max_bounds.config.enable_luau_watch);
    }

    // Remaining enum and boolean spellings.
    {
        const auto warn_one = parse_core_config(
            "log_level = warn\n"
            "enable_luau_watch = 1\n");
        CHECK(warn_one.ok);
        CHECK(warn_one.config.min_log_level == VISE_LOG_WARN);
        CHECK(warn_one.config.enable_luau_watch);
    }

    {
        const auto info_zero = parse_core_config(
            "log_level = info\n"
            "enable_luau_watch = 0\n"
            "enable_overlay = 0\n");
        CHECK(info_zero.ok);
        CHECK(info_zero.config.min_log_level == VISE_LOG_INFO);
        CHECK(!info_zero.config.enable_luau_watch);
        CHECK(!info_zero.config.enable_overlay);
    }

    {
        const auto overlay_explicit_true = parse_core_config(
            "enable_overlay = true\n");
        CHECK(overlay_explicit_true.ok);
        CHECK(overlay_explicit_true.config.enable_overlay);
    }

    {
        const auto overlay_explicit_one = parse_core_config(
            "enable_overlay = 1\n");
        CHECK(overlay_explicit_one.ok);
        CHECK(overlay_explicit_one.config.enable_overlay);
    }

    {
        const auto overlay_explicit_false = parse_core_config(
            "enable_overlay = false\n");
        CHECK(overlay_explicit_false.ok);
        CHECK(!overlay_explicit_false.config.enable_overlay);
    }

    {
        const auto watchdog_on = parse_core_config("Stop_Game_Watchdog = true\n");
        CHECK(watchdog_on.ok);
        CHECK(watchdog_on.config.stop_game_watchdog);
        CHECK(watchdog_on.config.enable_overlay);

        const auto watchdog_one = parse_core_config("stop_game_watchdog = 1\n");
        CHECK(watchdog_one.ok);
        CHECK(watchdog_one.config.stop_game_watchdog);

        const auto watchdog_off = parse_core_config("stop_game_watchdog = false\n");
        CHECK(watchdog_off.ok);
        CHECK(!watchdog_off.config.stop_game_watchdog);
    }

    {
        const auto save_blob_off = parse_core_config("enable_save_blob = false\n");
        CHECK(save_blob_off.ok);
        CHECK(!save_blob_off.config.enable_save_blob);

        const auto save_blob_zero = parse_core_config("Enable_Save_Blob = 0\n");
        CHECK(save_blob_zero.ok);
        CHECK(!save_blob_zero.config.enable_save_blob);

        const auto save_blob_on = parse_core_config("enable_save_blob = true\n");
        CHECK(save_blob_on.ok);
        CHECK(save_blob_on.config.enable_save_blob);

        const auto save_blob_bad = parse_core_config("enable_save_blob = maybe\n");
        CHECK(!save_blob_bad.ok);
        CHECK(save_blob_bad.config.enable_save_blob);
    }

    return true;
}

bool test_core_config_game_tick()
{
    // Missing key (every vise.ini written before game_tick existed): frame.
    CHECK(parse_core_config("[vise]\ntick_hz = 60\n").config.game_tick == GameTick::frame);

    const auto fixed = parse_core_config("[vise]\ngame_tick = fixed\ntick_hz = 90\n");
    CHECK(fixed.ok);
    CHECK(fixed.config.game_tick == GameTick::fixed);
    CHECK(fixed.config.tick_hz == 90u);

    const auto frame = parse_core_config("[vise]\ngame_tick = Frame ; every game frame\n");
    CHECK(frame.ok);
    CHECK(frame.config.game_tick == GameTick::frame);

    // Bad values are reported and leave the default; the other settings still apply.
    for (std::string_view bad : {"game_tick = 0", "game_tick = every", "game_tick = fixed60"}) {
        const auto result = parse_core_config(bad);
        CHECK(!result.ok);
        CHECK(!result.error.empty());
        CHECK(has_default_values(result.config));
    }
    const auto mixed = parse_core_config("[vise]\ngame_tick = sometimes\ntick_hz = 30\n");
    CHECK(!mixed.ok);
    CHECK(mixed.config.game_tick == GameTick::frame);
    CHECK(mixed.config.tick_hz == 30u);
    return true;
}

bool test_reject_out_of_range_numbers()
{
    for (std::string_view bad : {
             "tick_hz = 0",
             "tick_hz = 241",
             "tick_hz = -1",
             "tick_hz = +60",
             "tick_hz = 999999999999",
             "tick_hz = 60hz",
             "tick_hz =",
             "poll_interval_ms = 0",
             "poll_interval_ms = 4",
             "poll_interval_ms = 1001",
             "poll_interval_ms = -25",
             "poll_interval_ms = 25ms",
             "poll_interval_ms =",
         }) {
        const auto result = parse_core_config(bad);
        CHECK(!result.ok);
        CHECK(!result.error.empty());
        CHECK(has_default_values(result.config));
    }
    return true;
}

bool test_reject_invalid_booleans_and_log_levels()
{
    for (std::string_view bad : {
             "enable_luau_watch = yes",
             "enable_luau_watch = no",
             "enable_luau_watch = on",
             "enable_luau_watch = off",
             "enable_luau_watch = 2",
             "enable_luau_watch =",
             "enable_plugin_watch = maybe",
             "enable_plugin_watch = 2",
             "enable_plugin_watch =",
             "enable_overlay = yes",
             "enable_overlay = no",
             "enable_overlay = on",
             "enable_overlay = off",
             "enable_overlay = 2",
             "stop_game_watchdog = yes",
             "stop_game_watchdog = 2",
             "enable_overlay =",
             "log_level = verbose",
             "log_level = warning",
             "log_level = fatal",
             "log_level = 2",
             "log_level =",
         }) {
        const auto result = parse_core_config(bad);
        CHECK(!result.ok);
        CHECK(!result.error.empty());
        CHECK(has_default_values(result.config));
    }
    return true;
}

bool test_plugin_watch_config()
{
    for (const std::string_view value : {"true", "1", "false", "0"}) {
        const auto result = parse_core_config("[vise]\nenable_plugin_watch = " + std::string(value));
        CHECK(result.ok);
        CHECK(result.config.enable_plugin_watch == (value == "true" || value == "1"));
    }
    return true;
}

bool test_reject_path_traversal_and_absolute_paths()
{
    for (std::string_view key : {"profiles_dir", "plugins_dir", "scripts_dir"}) {
        for (std::string_view bad_path : {
                 "..",
                 "../outside",
                 "sub/..",
                 "sub/../other",
                 "..\\outside",
                 "sub\\..",
                 "sub\\..\\other",
                 "/etc/vise",
                 "\\Windows\\Temp",
                 "\\\\server\\share",
                 "C:\\vise\\scripts",
                 "C:relative",
                 "scripts:stream",
                 "",
             }) {
            const std::string line = std::string(key) + " = " + std::string(bad_path);
            const auto result = parse_core_config(line);
            CHECK(!result.ok);
            CHECK(!result.error.empty());
            CHECK(has_default_values(result.config));
        }
    }
    return true;
}

bool test_bad_lines_keep_the_other_settings()
{
    const auto result = parse_core_config(
        "tick_hz = 120\n"
        "unknown_key = 1\n"
        "enable_overlay = true\n"
        "poll_interval_ms = fast\n"
        "no equals sign\n"
        "log_level = debug\n");
    CHECK(!result.ok);
    CHECK(result.config.tick_hz == 120u);
    CHECK(result.config.enable_overlay);
    CHECK(result.config.min_log_level == VISE_LOG_DEBUG);
    CHECK(result.config.poll_interval_ms == 25u);
    CHECK(result.error.find("line 2: unknown key 'unknown_key'") != std::string::npos);
    CHECK(result.error.find("line 4: poll_interval_ms") != std::string::npos);
    CHECK(result.error.find("line 5: expected") != std::string::npos);
    return true;
}

bool test_reject_syntax_and_unknown_entries()
{
    for (std::string_view bad : {
             "[other]\ntick_hz = 60\n",
             "[vise\ntick_hz = 60\n",
             "tick_hz\n",
             "= 60\n",
             "unknown_key = 1\n",
         }) {
        const auto result = parse_core_config(bad);
        CHECK(!result.ok);
        CHECK(!result.error.empty());
        CHECK(has_default_values(result.config));
    }
    return true;
}

bool test_reject_nul_and_oversized_configs()
{
    const std::string with_nul("tick_hz = 60\0\n", 14u);
    const auto nul_res = parse_core_config(with_nul);
    CHECK(!nul_res.ok);
    CHECK(!nul_res.error.empty());
    CHECK(has_default_values(nul_res.config));

    const auto bom_only = parse_core_config("\xEF\xBB\xBF");
    CHECK(bom_only.ok);
    CHECK(has_default_values(bom_only.config));

    const std::string oversized(256u * 1024u + 1u, ' ');
    const auto oversized_parse = parse_core_config(oversized);
    CHECK(!oversized_parse.ok);
    CHECK(!oversized_parse.error.empty());
    CHECK(has_default_values(oversized_parse.config));

    ScopedTempDir dir;
    CHECK(dir.create("vise-core-config-oversized"));
    const auto big_path = dir.path() / "vise.ini";
    CHECK(write_text_file(big_path, oversized));
    const auto oversized_load = load_core_config_file(big_path);
    CHECK(!oversized_load.ok);
    CHECK(oversized_load.file_found);
    CHECK(!oversized_load.error.empty());
    CHECK(has_default_values(oversized_load.config));
    return true;
}

bool test_accept_luau_section_and_limits()
{
    const auto result = parse_core_config(
        "[vise]\n"
        "max_storage_bytes = 262144\n"
        "tick_hz = 60\n"
        "[luau]\n"
        "max_scripts = 8\n"
        "max_source_bytes = 65536\n"
        "max_storage_bytes = 262144\n"
        "max_memory_bytes = 16777216\n");
    CHECK(result.ok);
    CHECK(result.error.empty());
    CHECK(result.config.tick_hz == 60u);
    return true;
}

} // namespace

int main()
{
    if (!test_missing_file_returns_defaults())
        return 1;
    if (!test_valid_full_ini_parsing())
        return 1;
    if (!test_reject_out_of_range_numbers())
        return 1;
    if (!test_core_config_game_tick())
        return 1;
    if (!test_reject_invalid_booleans_and_log_levels())
        return 1;
    if (!test_plugin_watch_config())
        return 1;
    if (!test_reject_path_traversal_and_absolute_paths())
        return 1;
    if (!test_bad_lines_keep_the_other_settings())
        return 1;
    if (!test_reject_syntax_and_unknown_entries())
        return 1;
    if (!test_reject_nul_and_oversized_configs())
        return 1;
    if (!test_accept_luau_section_and_limits())
        return 1;

    std::puts("VISE core config tests passed");
    return 0;
}
