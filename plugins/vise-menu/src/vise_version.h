#pragma once

// Single stamp for the VISE Menu build. The header badge and the Live Diagnostics
// row both read this, so a version bump cannot go stale in only one of them.
// Bump kViseVersionMajor / Minor / Patch. The badge and the build sentence are
// formatted from those integers. kViseTargetGameBuild is the supported GTA VI build.

#include <cstddef>
#include <string_view>

namespace vise_menu {

inline constexpr int kViseVersionMajor = 1;
inline constexpr int kViseVersionMinor = 0;
inline constexpr int kViseVersionPatch = 0;
inline constexpr char kViseTargetGameBuild[] = "1.0.2.1";

// GCC does not treat "address of a static array == nullptr" as a core constant
// expression, so a const char* parameter cannot be null-checked inside constexpr.
// Build the view from the array bound and an explicit length instead. The
// (pointer, length) constructor does not compare the pointer with nullptr.
template <std::size_t N>
constexpr std::size_t version_lit_len(const char (&text)[N]) noexcept {
    std::size_t n = 0;
    while (n < N && text[n] != '\0') {
        ++n;
    }
    return n;
}

template <std::size_t N>
constexpr std::string_view version_lit(const char (&text)[N]) noexcept {
    return std::string_view(text, version_lit_len(text));
}

template <std::size_t N>
constexpr std::string_view version_lit_tail(const char (&text)[N]) noexcept {
    const std::size_t n = version_lit_len(text);
    if (n == 0) {
        return std::string_view(text, 0);
    }
    return std::string_view(text + 1, n - 1);
}

constexpr std::size_t version_append_u32(char* dst, std::size_t cap, std::size_t i, unsigned value) noexcept {
    char tmp[10] = {};
    int n = 0;
    unsigned cursor = value;
    do {
        tmp[n] = static_cast<char>('0' + static_cast<int>(cursor % 10u));
        ++n;
        cursor /= 10u;
    } while (cursor != 0u && n < 10);
    for (int k = n - 1; k >= 0; --k) {
        if (i + 1u < cap) {
            dst[i] = tmp[k];
            ++i;
        }
    }
    return i;
}

constexpr std::size_t version_append_lit(char* dst, std::size_t cap, std::size_t i, std::string_view lit) noexcept {
    for (std::size_t k = 0; k < lit.size(); ++k) {
        if (i + 1u < cap) {
            dst[i] = lit[k];
            ++i;
        }
    }
    return i;
}

struct ViseVersionText {
    char badge[16];
    char build[64];

    constexpr ViseVersionText() noexcept : badge{}, build{} {
        std::size_t b = 0;
        badge[b++] = 'v';
        b = version_append_u32(badge, sizeof(badge), b, static_cast<unsigned>(kViseVersionMajor));
        if (b + 1u < sizeof(badge)) {
            badge[b++] = '.';
        }
        b = version_append_u32(badge, sizeof(badge), b, static_cast<unsigned>(kViseVersionMinor));
        if (b + 1u < sizeof(badge)) {
            badge[b++] = '.';
        }
        b = version_append_u32(badge, sizeof(badge), b, static_cast<unsigned>(kViseVersionPatch));
        if (b < sizeof(badge)) {
            badge[b] = '\0';
        }

        std::size_t i = 0;
        i = version_append_lit(build, sizeof(build), i, version_lit("vise-menu "));
        i = version_append_u32(build, sizeof(build), i, static_cast<unsigned>(kViseVersionMajor));
        if (i + 1u < sizeof(build)) {
            build[i++] = '.';
        }
        i = version_append_u32(build, sizeof(build), i, static_cast<unsigned>(kViseVersionMinor));
        if (i + 1u < sizeof(build)) {
            build[i++] = '.';
        }
        i = version_append_u32(build, sizeof(build), i, static_cast<unsigned>(kViseVersionPatch));
        i = version_append_lit(build, sizeof(build), i, version_lit(" (GTA VI "));
        i = version_append_lit(build, sizeof(build), i, version_lit(kViseTargetGameBuild));
        if (i + 1u < sizeof(build)) {
            build[i++] = ')';
        }
        if (i < sizeof(build)) {
            build[i] = '\0';
        }
    }
};

inline constexpr ViseVersionText kViseVersionText{};

constexpr bool version_text_contains(std::string_view hay, std::string_view needle) noexcept {
    if (needle.empty() || needle.size() > hay.size()) {
        return needle.empty();
    }
    for (std::size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        std::size_t j = 0;
        while (j < needle.size() && hay[i + j] == needle[j]) {
            ++j;
        }
        if (j == needle.size()) {
            return true;
        }
    }
    return false;
}

static_assert(kViseVersionText.badge[0] == 'v');
static_assert(kViseVersionText.badge[1] != '\0');
static_assert(kViseVersionText.build[0] == 'v');
static_assert(version_text_contains(version_lit(kViseVersionText.build), version_lit_tail(kViseVersionText.badge)));
static_assert(version_text_contains(version_lit(kViseVersionText.build), version_lit(kViseTargetGameBuild)));
static_assert(version_text_contains(version_lit(kViseVersionText.build), version_lit("vise-menu ")));

} // namespace vise_menu
