#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace vise_mnk {

inline constexpr float kSensitivityMin        = 0.10f;
inline constexpr float kSensitivityMax        = 5.00f;
inline constexpr float kSensitivityDefault    = 1.00f;

inline constexpr float kAimSensMultMin        = 0.15f;
inline constexpr float kAimSensMultMax        = 1.50f;
inline constexpr float kAimSensMultDefault    = 0.60f;

inline constexpr float kDeadzoneCompMin       = 0.00f;
inline constexpr float kDeadzoneCompMax       = 0.35f;
inline constexpr float kDeadzoneCompDefault   = 0.14f;

inline constexpr float kMouseSmoothingMin     = 0.00f;
inline constexpr float kMouseSmoothingMax     = 0.80f;
inline constexpr float kMouseSmoothingDefault = 0.35f;

inline constexpr float kWalkScaleMin          = 0.20f;
inline constexpr float kWalkScaleMax          = 0.80f;
inline constexpr float kWalkScaleDefault      = 0.45f;

inline constexpr std::uintmax_t kMaxConfigFileBytes = 256u * 1024u;

struct MnkConfig {
    bool enabled = true;
    bool mouse_look_on_start = false;
    float sensitivity = kSensitivityDefault;
    float aim_sens_mult = kAimSensMultDefault;
    float deadzone_comp = kDeadzoneCompDefault;
    float mouse_smoothing = kMouseSmoothingDefault;
    bool invert_y = false;
    float walk_scale = kWalkScaleDefault;
    bool mouse_wheel_enabled = false;
};

namespace detail {

inline std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1u);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1u);
    }
    return sv;
}

inline std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const unsigned char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

[[nodiscard]] inline bool try_parse_bool(std::string_view raw, bool& out) noexcept {
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        out = true;
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        out = false;
        return true;
    }
    return false;
}

inline bool parse_bool(std::string_view raw, bool fallback) noexcept {
    bool parsed = fallback;
    return try_parse_bool(raw, parsed) ? parsed : fallback;
}

inline float clamp_finite(float val, float fallback, float min_val, float max_val) noexcept {
    if (!std::isfinite(val)) {
        return fallback;
    }
    const float clamped = std::clamp(val, min_val, max_val);
    return (clamped == 0.0f) ? 0.0f : clamped;
}

// Locale-independent decimal float parser (handles optional +/- sign and decimal point).
inline float parse_float(std::string_view raw, float fallback, float min_val, float max_val) noexcept {
    const std::string_view s = trim_ascii(raw);
    if (s.empty()) {
        return fallback;
    }

    std::size_t i = 0u;
    bool negative = false;
    if (s[i] == '+') {
        ++i;
    } else if (s[i] == '-') {
        negative = true;
        ++i;
    }
    if (i >= s.size()) {
        return fallback;
    }

    double value = 0.0;
    bool saw_digit = false;
    bool overflowed = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        saw_digit = true;
        if (!overflowed) {
            value = value * 10.0 + static_cast<double>(s[i] - '0');
            if (value > 1e15) {
                overflowed = true;
            }
        }
        ++i;
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        double frac = 0.1;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            saw_digit = true;
            if (!overflowed && frac > 0.0) {
                value += static_cast<double>(s[i] - '0') * frac;
                frac *= 0.1;
            }
            ++i;
        }
    }
    if (!saw_digit || i != s.size()) {
        return fallback;
    }
    if (overflowed) {
        return negative ? min_val : max_val;
    }
    if (negative) {
        value = -value;
    }
    const double clamped = std::clamp(value, static_cast<double>(min_val), static_cast<double>(max_val));
    return clamp_finite(static_cast<float>(clamped), fallback, min_val, max_val);
}

// Locale-independent fixed 2-decimal formatter (always emits '.' decimal separator).
inline std::string format_fixed_2(float value) {
    const double d = std::isfinite(value)
        ? std::clamp(static_cast<double>(value), -1e15, 1e15)
        : 0.0;
    const long long scaled = std::llround(d * 100.0);
    const bool neg = (scaled < 0);
    const unsigned long long abs_scaled = neg
        ? static_cast<unsigned long long>(-(scaled + 1)) + 1ull
        : static_cast<unsigned long long>(scaled);
    const unsigned long long whole = abs_scaled / 100ull;
    const unsigned long long frac = abs_scaled % 100ull;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%s%llu.%02llu", neg ? "-" : "", whole, frac);
    return std::string(buf);
}

} // namespace detail

inline MnkConfig clamp_mnk_config(MnkConfig cfg) noexcept {
    cfg.sensitivity = detail::clamp_finite(
        cfg.sensitivity, kSensitivityDefault, kSensitivityMin, kSensitivityMax);
    cfg.aim_sens_mult = detail::clamp_finite(
        cfg.aim_sens_mult, kAimSensMultDefault, kAimSensMultMin, kAimSensMultMax);
    cfg.deadzone_comp = detail::clamp_finite(
        cfg.deadzone_comp, kDeadzoneCompDefault, kDeadzoneCompMin, kDeadzoneCompMax);
    cfg.mouse_smoothing = detail::clamp_finite(
        cfg.mouse_smoothing, kMouseSmoothingDefault, kMouseSmoothingMin, kMouseSmoothingMax);
    cfg.walk_scale = detail::clamp_finite(
        cfg.walk_scale, kWalkScaleDefault, kWalkScaleMin, kWalkScaleMax);
    return cfg;
}

inline MnkConfig parse_config_text(std::string_view text, bool* out_enabled_explicit = nullptr) {
    if (out_enabled_explicit != nullptr) {
        *out_enabled_explicit = false;
    }
    // Strip leading UTF-8 BOM written by Windows editors (Notepad / PowerShell).
    if (text.size() >= 3u &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3u);
    }

    MnkConfig cfg{};
    bool in_target_section = true;
    bool force_enable = false;
    std::size_t pos = 0u;
    while (pos < text.size()) {
        std::size_t eol = text.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = text.size();
        }
        std::string_view line = text.substr(pos, eol - pos);
        pos = (eol < text.size()) ? (eol + 1u) : text.size();

        const std::size_t hash_pos = line.find('#');
        if (hash_pos != std::string_view::npos) {
            line = line.substr(0u, hash_pos);
        }
        const std::size_t semi_pos = line.find(';');
        if (semi_pos != std::string_view::npos) {
            line = line.substr(0u, semi_pos);
        }
        line = detail::trim_ascii(line);
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[') {
            const std::size_t close = line.find(']');
            if (close != std::string_view::npos && detail::trim_ascii(line.substr(close + 1u)).empty()) {
                const std::string section = detail::to_lower_ascii(
                    detail::trim_ascii(line.substr(1u, close - 1u)));
                in_target_section = (section == "vise-mnk" || section == "vise_mnk");
            } else {
                in_target_section = false;
            }
            continue;
        }
        if (!in_target_section) {
            continue;
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = detail::to_lower_ascii(detail::trim_ascii(line.substr(0u, eq)));
        const std::string_view val = detail::trim_ascii(line.substr(eq + 1u));

        if (key == "enabled") {
            bool parsed_enabled = cfg.enabled;
            if (detail::try_parse_bool(val, parsed_enabled)) {
                cfg.enabled = parsed_enabled;
                if (out_enabled_explicit != nullptr) {
                    *out_enabled_explicit = true;
                }
            }
        } else if (key == "force_enable") {
            // Last valid `force_enable` wins. `1` is applied after the loop so
            // it opts in even when `enabled = 0` appears in the same file.
            // `0` does not itself opt in or opt out.
            bool parsed_force = false;
            if (detail::try_parse_bool(val, parsed_force)) {
                force_enable = parsed_force;
            }
        } else if (key == "mouse_look_on_start") {
            cfg.mouse_look_on_start = detail::parse_bool(val, cfg.mouse_look_on_start);
        } else if (key == "sensitivity") {
            cfg.sensitivity = detail::parse_float(val, cfg.sensitivity, kSensitivityMin, kSensitivityMax);
        } else if (key == "aim_sens_mult" || key == "aim_sensitivity") {
            cfg.aim_sens_mult = detail::parse_float(val, cfg.aim_sens_mult, kAimSensMultMin, kAimSensMultMax);
        } else if (key == "deadzone_comp") {
            cfg.deadzone_comp = detail::parse_float(val, cfg.deadzone_comp, kDeadzoneCompMin, kDeadzoneCompMax);
        } else if (key == "mouse_smoothing") {
            cfg.mouse_smoothing = detail::parse_float(
                val, cfg.mouse_smoothing, kMouseSmoothingMin, kMouseSmoothingMax);
        } else if (key == "invert_y") {
            cfg.invert_y = detail::parse_bool(val, cfg.invert_y);
        } else if (key == "walk_scale") {
            cfg.walk_scale = detail::parse_float(val, cfg.walk_scale, kWalkScaleMin, kWalkScaleMax);
        } else if (key == "mouse_wheel_enabled" || key == "wheel_dpad") {
            cfg.mouse_wheel_enabled = detail::parse_bool(val, cfg.mouse_wheel_enabled);
        }
    }
    if (force_enable) {
        cfg.enabled = true;
        if (out_enabled_explicit != nullptr) {
            *out_enabled_explicit = true;
        }
    }
    return cfg;
}

inline std::string serialize_mnk_config(const MnkConfig& raw_cfg) {
    const MnkConfig cfg = clamp_mnk_config(raw_cfg);
    std::string out;
    out.reserve(320u);
    out += "# VISE Universal PC Mouse & Keyboard Plugin (vise-mnk.asi)\n";
    out += "[vise-mnk]\n";
    out += "enabled = ";
    out += cfg.enabled ? "1\n" : "0\n";
    out += "mouse_look_on_start = ";
    out += cfg.mouse_look_on_start ? "1\n" : "0\n";
    out += "sensitivity = ";
    out += detail::format_fixed_2(cfg.sensitivity);
    out += "\n";
    out += "aim_sens_mult = ";
    out += detail::format_fixed_2(cfg.aim_sens_mult);
    out += "\n";
    out += "deadzone_comp = ";
    out += detail::format_fixed_2(cfg.deadzone_comp);
    out += "\n";
    out += "mouse_smoothing = ";
    out += detail::format_fixed_2(cfg.mouse_smoothing);
    out += "\n";
    out += "invert_y = ";
    out += cfg.invert_y ? "1\n" : "0\n";
    out += "walk_scale = ";
    out += detail::format_fixed_2(cfg.walk_scale);
    out += "\n";
    out += "mouse_wheel_enabled = ";
    out += cfg.mouse_wheel_enabled ? "1\n" : "0\n";
    return out;
}

inline std::string serialize_config_text(const MnkConfig& cfg) {
    return serialize_mnk_config(cfg);
}

inline MnkConfig load_config_file(const std::filesystem::path& path,
                                  bool* out_found = nullptr,
                                  bool* out_enabled_explicit = nullptr) {
    if (out_found != nullptr) {
        *out_found = false;
    }
    if (out_enabled_explicit != nullptr) {
        *out_enabled_explicit = false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return MnkConfig{};
    }
    ec.clear();
    const std::uintmax_t file_bytes = std::filesystem::file_size(path, ec);
    if (ec || file_bytes > kMaxConfigFileBytes) {
        return MnkConfig{};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return MnkConfig{};
    }
    std::string content(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    if (in.bad()) {
        return MnkConfig{};
    }
    if (out_found != nullptr) {
        *out_found = true;
    }
    return parse_config_text(content, out_enabled_explicit);
}

inline MnkConfig load_mnk_config(const std::filesystem::path& path,
                                 bool* out_found = nullptr,
                                 bool* out_enabled_explicit = nullptr) {
    return load_config_file(path, out_found, out_enabled_explicit);
}

inline bool save_mnk_config(const std::filesystem::path& path, const MnkConfig& cfg) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::string text = serialize_mnk_config(cfg);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return out.good();
}

inline bool save_config_file(const std::filesystem::path& path, const MnkConfig& cfg) {
    return save_mnk_config(path, cfg);
}

// UTF-8, not path::string(): that converts through the system code page and
// throws on a name the code page cannot spell.
inline std::string utf8_filename(const std::filesystem::path& path) {
    const auto name = path.filename().u8string();
    return std::string(name.begin(), name.end());
}

inline std::string utf8_path(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

inline std::filesystem::path resolve_base_dir(const std::filesystem::path& plugin_dir) {
    std::filesystem::path normalized = plugin_dir;
    while (normalized.filename().empty() &&
           normalized.has_parent_path() &&
           normalized != normalized.parent_path()) {
        normalized = normalized.parent_path();
    }
    const auto leaf = utf8_filename(normalized);
    if (detail::to_lower_ascii(leaf) == "plugins" && normalized.has_parent_path()) {
        return normalized.parent_path();
    }
    return normalized;
}

// Signals that the host runner already provides native 1:1 PC mouse & keyboard
// (LarpCity, CNF-Larp, LARPSLOP, VODKA, VictoryBogdy, Tequila, NERR, PengVIn, …).
// On such runners, vise-mnk starts in standby (disabled, zero Raw Input hook,
// no ShowCursor / ClipCursor) unless the user explicitly opts in with
// `enabled = 1` or `force_enable = 1` in vise-mnk.ini.
//
// exe_name may be a basename or a full path. module_names and directory_hints
// are extra names or paths separated by newline, semicolon, pipe, or slashes.
// A renamed executable still standbys when a parent folder matches a runner or
// when bindings.ini / another native-MnK marker is present.
struct NativeMnkRunnerProbe {
    std::string_view exe_name{};
    bool has_larp_env = false;
    bool has_controls_ini = false;
    std::string_view module_names{};
    std::string_view directory_hints{};
    bool has_bindings_ini = false;
    bool has_native_mnk_marker = false;
};

struct NativeMnkMarkerHits {
    bool has_bindings_ini = false;
    bool has_controls_ini = false;
    bool has_native_mnk_marker = false;
};

namespace detail {

[[nodiscard]] inline bool is_mnk_name_sep(char ch) noexcept {
    return ch == '/' || ch == '\\' || ch == '\n' || ch == '\r' || ch == ';' || ch == '|';
}

[[nodiscard]] inline bool is_ascii_alnum(char ch) noexcept {
    const auto u = static_cast<unsigned char>(ch);
    return (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
}

// Token at a boundary: "my-nerr" and "nerr2" match, "nerrick" does not.
[[nodiscard]] inline bool contains_bounded_token(std::string_view hay, std::string_view token) noexcept {
    if (token.empty() || hay.size() < token.size()) {
        return false;
    }
    std::size_t pos = 0u;
    while (pos + token.size() <= hay.size()) {
        const std::size_t found = hay.find(token, pos);
        if (found == std::string_view::npos) {
            return false;
        }
        const bool left_ok = (found == 0u) || !is_ascii_alnum(hay[found - 1u]);
        const std::size_t end = found + token.size();
        const bool right_ok = (end == hay.size()) || !is_ascii_alnum(hay[end]) ||
                              (hay[end] >= '0' && hay[end] <= '9');
        if (left_ok && right_ok) {
            return true;
        }
        pos = found + 1u;
    }
    return false;
}

[[nodiscard]] inline const char* match_native_mnk_component(std::string_view comp) noexcept {
    if (comp.empty() || comp == "." || comp == "..") {
        return nullptr;
    }
    std::string_view stem = comp;
    for (const char* ext : {".exe", ".dll", ".asi", ".so"}) {
        const std::string_view extension(ext);
        if (stem.size() > extension.size() && stem.ends_with(extension)) {
            stem.remove_suffix(extension.size());
            break;
        }
    }
    if (stem.starts_with("cnf-") || stem.starts_with("cnf_")) {
        stem.remove_prefix(4u);
    }
    if (stem.empty()) {
        return nullptr;
    }

    // Longer names first so "victorybogdy" is not reported as "victory" or "bogdy".
    for (const char* runner : {"victorybogdy", "oceandrive", "kittygasm", "kelvaroq", "scarlett",
                               "victory", "pengvin", "tequila", "gimzzy", "minixs",
                               "darner", "thanos", "vodka", "dilih", "bogdy", "jaxe",
                               "nerr", "vice"}) {
        const std::string_view token(runner);
        if (stem == token) {
            return runner;
        }
        if (stem.size() > token.size() && stem.starts_with(token)) {
            const char sep = stem[token.size()];
            if (sep == '-' || sep == '_' || sep == '.' || sep == ' ' ||
                (sep >= '0' && sep <= '9')) {
                return runner;
            }
        }
    }
    for (const char* family : {"thanos", "kittygasm", "larp"}) {
        if (stem.starts_with(family)) {
            return family;
        }
    }
    if (stem.find("-larp") != std::string_view::npos ||
        stem.find("_larp") != std::string_view::npos) {
        return "larp";
    }
    // Embedded in a compound module or folder (BogdyMenu.asi, PengVIn, notpengvin).
    // "victory" is intentionally not a substring: "revictory" must stay active.
    for (const char* embedded : {"victorybogdy", "bogdy", "tequila", "pengvin"}) {
        if (stem.find(embedded) != std::string_view::npos) {
            return embedded;
        }
    }
    if (contains_bounded_token(stem, "nerr")) {
        return "nerr";
    }
    return nullptr;
}

[[nodiscard]] inline const char* match_native_mnk_text(std::string_view text) {
    const std::string_view trimmed = trim_ascii(text);
    if (trimmed.empty()) {
        return nullptr;
    }
    const std::string lower = to_lower_ascii(trimmed);
    std::size_t i = 0u;
    while (i < lower.size()) {
        while (i < lower.size() && is_mnk_name_sep(lower[i])) {
            ++i;
        }
        std::size_t j = i;
        while (j < lower.size() && !is_mnk_name_sep(lower[j])) {
            ++j;
        }
        if (j > i) {
            if (const char* hit = match_native_mnk_component(std::string_view(lower).substr(i, j - i))) {
                return hit;
            }
        }
        i = j;
    }
    return nullptr;
}

} // namespace detail

[[nodiscard]] inline const char* detect_native_mnk_runner_reason(const NativeMnkRunnerProbe& probe) {
    if (const char* hit = detail::match_native_mnk_text(probe.exe_name)) {
        return hit;
    }
    if (const char* hit = detail::match_native_mnk_text(probe.module_names)) {
        return hit;
    }
    if (const char* hit = detail::match_native_mnk_text(probe.directory_hints)) {
        return hit;
    }
    if (probe.has_larp_env) {
        return "LARP_* runner environment";
    }
    if (probe.has_controls_ini) {
        return "runner controls.ini";
    }
    if (probe.has_bindings_ini) {
        return "bindings.ini";
    }
    if (probe.has_native_mnk_marker) {
        return "runner-native MnK marker";
    }
    return nullptr;
}

// Leaf names from the executable's directory upward (the exe filename itself is
// not included). Callers pass this as NativeMnkRunnerProbe::directory_hints so
// a renamed binary inside a Bogdy / Tequila / NERR / PengVIn tree still matches.
[[nodiscard]] inline std::string native_mnk_directory_hints(const std::filesystem::path& exe_or_dir) {
    std::filesystem::path dir = exe_or_dir;
    if (!dir.empty() && dir.has_parent_path()) {
        const std::string leaf_lower = detail::to_lower_ascii(utf8_filename(dir));
        if (leaf_lower.ends_with(".exe") || leaf_lower.ends_with(".dll") ||
            leaf_lower.ends_with(".asi") || leaf_lower.ends_with(".so")) {
            dir = dir.parent_path();
        }
    }
    std::string out;
    for (int depth = 0; depth < 6 && !dir.empty(); ++depth) {
        const std::string leaf = utf8_filename(dir);
        if (!leaf.empty() && leaf != "." && leaf != ".." ) {
            if (!out.empty()) {
                out.push_back('\n');
            }
            out += leaf;
        }
        if (!dir.has_parent_path() || dir.parent_path() == dir) {
            break;
        }
        dir = dir.parent_path();
    }
    return out;
}

// Marker files that mean the runner (or a native MnK pack beside it) already
// owns mouse-look. bindings.ini is Victory / VictoryBogdy / CNF. controls.ini
// is the Larp family. truekeys.ini is the truekeys native MnK install.
[[nodiscard]] inline NativeMnkMarkerHits scan_native_mnk_markers(const std::filesystem::path& dir) {
    NativeMnkMarkerHits hits{};
    if (dir.empty()) {
        return hits;
    }
    const auto present = [&](const char* name) {
        std::error_code ec;
        return std::filesystem::is_regular_file(dir / name, ec) && !ec;
    };
    hits.has_bindings_ini = present("bindings.ini");
    hits.has_controls_ini = present("controls.ini") || present("controls.example.ini");
    hits.has_native_mnk_marker = present("truekeys.ini");
    return hits;
}

[[nodiscard]] inline bool should_auto_standby_for_native_runner(
    bool enabled_explicit_in_config,
    const NativeMnkRunnerProbe& probe,
    const char** out_reason = nullptr) {
    const char* reason = detect_native_mnk_runner_reason(probe);
    if (out_reason != nullptr) {
        *out_reason = reason;
    }
    return !enabled_explicit_in_config && reason != nullptr;
}

} // namespace vise_mnk
