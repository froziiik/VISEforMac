#pragma once

#include <atomic>
#include <cstddef>
#include <string_view>

namespace vise::linux_preload {

// How the LD_PRELOAD constructor brings up the worker thread.
// Linux rejects unshare(CLONE_NEWUSER) with EINVAL once the process has
// more than one thread, so the constructor must not spawn the worker
// before the host has had a chance to unshare.
enum class PreloadBoot : unsigned char {
    Disabled = 0, // VISE_LINUX_DISABLE=1: stay dormant until an explicit API call
    Eager = 1,    // VISE_LINUX_EAGER_WORKER=1 or VISE_LINUX_EAGER_INIT=1
    Deferred = 2  // single-threaded until unshare() returns 0 or pthread_create
};

struct PreloadBootInput {
    bool disable = false;             // VISE_LINUX_DISABLE=1
    bool eager_init = false;          // VISE_LINUX_EAGER_INIT=1
    bool eager_worker = false;        // VISE_LINUX_EAGER_WORKER=1
    bool defer_worker = false;        // VISE_LINUX_DEFER_WORKER=1
    bool defer_unshare = false;       // VISE_LINUX_DEFER_UNSHARE=1
    bool process_is_pengvin = false;  // basename contains "pengvin"
    bool process_is_helper = false;   // bwrap, sh, steam-runtime, launcher GUI
    bool target_comm_mismatch = false; // VISE_LINUX_TARGET_COMM set and this process is absent
};

// True only for the exact value "1", matching VISE_LINUX_DISABLE.
[[nodiscard]] constexpr bool env_flag_one(const char* value) noexcept
{
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}

// Case-insensitive substring match. "pengvin-linux" and "PengVIn" both hit.
[[nodiscard]] constexpr bool name_has_pengvin(std::string_view name) noexcept
{
    constexpr char needle[] = {'p', 'e', 'n', 'g', 'v', 'i', 'n'};
    constexpr std::size_t needle_len = sizeof(needle);
    if (name.size() < needle_len)
        return false;
    for (std::size_t i = 0; i + needle_len <= name.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle_len; ++j) {
            char c = name[i + j];
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
            if (c != needle[j]) {
                match = false;
                break;
            }
        }
        if (match)
            return true;
    }
    return false;
}

// Final path component. Slashes in a directory that happens to contain
// "pengvin" must not force deferral of an unrelated binary.
[[nodiscard]] constexpr std::string_view path_basename(std::string_view path) noexcept
{
    const auto slash = path.find_last_of("/\\");
    if (slash == std::string_view::npos)
        return path;
    return path.substr(slash + 1u);
}

[[nodiscard]] constexpr char ascii_lower(char c) noexcept
{
    if (c >= 'A' && c <= 'Z')
        return static_cast<char>(c - 'A' + 'a');
    return c;
}

[[nodiscard]] constexpr bool ascii_ieq(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return false;
    }
    return true;
}

[[nodiscard]] constexpr bool starts_with_ci(std::string_view text, std::string_view prefix) noexcept
{
    if (text.size() < prefix.size())
        return false;
    return ascii_ieq(text.substr(0, prefix.size()), prefix);
}

[[nodiscard]] constexpr bool ends_with_ci(std::string_view text, std::string_view suffix) noexcept
{
    if (text.size() < suffix.size())
        return false;
    return ascii_ieq(text.substr(text.size() - suffix.size()), suffix);
}

// LD_PRELOAD is inherited across exec. These basenames are wrappers, shells,
// and launcher GUIs. Starting the worker inside them breaks a later
// unshare(CLONE_NEWUSER) (EINVAL once the process is multithreaded) and
// attaches VISE to the wrong process.
[[nodiscard]] constexpr bool name_is_preload_helper(std::string_view name) noexcept
{
    if (name.empty() || name == "." || name == "..")
        return false;
    constexpr std::string_view exact[] = {
        "sh", "bash", "dash", "ash", "zsh", "ksh", "busybox",
        "bwrap", "bubblewrap",
        "env", "timeout", "nohup", "nice", "stdbuf", "catchsegv",
        "xdg-dbus-proxy",
        "gio-launch-desktop", "gtk-launch", "gtk4-launch",
        "pressure-vessel", "pressure-vessel-wrap", "pressure-vessel-adverb",
        "pv-adverb", "pv-verify",
        "steam", "steamwebhelper",
        "pengvin-launcher", "pengvin-gui",
    };
    for (const std::string_view item : exact) {
        if (ascii_ieq(name, item))
            return true;
    }
    if (starts_with_ci(name, "ld-linux") || starts_with_ci(name, "ld-musl"))
        return true;
    if (ends_with_ci(name, "-launcher"))
        return true;
    constexpr std::string_view runtime = "steam-runtime";
    if (name.size() >= runtime.size()) {
        for (std::size_t i = 0; i + runtime.size() <= name.size(); ++i) {
            if (ascii_ieq(name.substr(i, runtime.size()), runtime))
                return true;
        }
    }
    return false;
}

// One comma-separated token. "pengvin" matches "pengvin" and "pengvin-linux".
// "sh" does not match "shutdown".
[[nodiscard]] constexpr bool comm_token_matches(std::string_view token, std::string_view name) noexcept
{
    while (!token.empty() && (token.front() == ' ' || token.front() == '\t'))
        token.remove_prefix(1);
    while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
        token.remove_suffix(1);
    if (token.empty() || name.empty())
        return false;
    if (ascii_ieq(token, name))
        return true;
    if (name.size() > token.size() && starts_with_ci(name, token)) {
        const char next = name[token.size()];
        if (next == '-' || next == '.')
            return true;
    }
    return false;
}

// Empty list means the variable is unset: every non-helper process is eligible.
// A non-empty list allows only basenames that match one token.
[[nodiscard]] constexpr bool comm_list_allows(std::string_view list, std::string_view name) noexcept
{
    if (list.empty())
        return true;
    std::size_t start = 0;
    while (start <= list.size()) {
        const std::size_t comma = list.find(',', start);
        const std::size_t stop = (comma == std::string_view::npos) ? list.size() : comma;
        if (comm_token_matches(list.substr(start, stop - start), name))
            return true;
        if (comma == std::string_view::npos)
            break;
        start = comma + 1;
    }
    return false;
}

[[nodiscard]] constexpr PreloadBoot decide_preload_boot(const PreloadBootInput& in) noexcept
{
    // Helpers stay dormant even if a wrapper exported VISE_LINUX_EAGER_*.
    // Inherited LD_PRELOAD must not spawn a thread inside bwrap or a shell.
    if (in.disable || in.process_is_helper || in.target_comm_mismatch)
        return PreloadBoot::Disabled;
    // Opt back into the historical constructor spawn. This wins over PengVIn
    // detection and over VISE_LINUX_DEFER_* so a renamed or wrapped runner
    // can still force the old behavior.
    if (in.eager_init || in.eager_worker)
        return PreloadBoot::Eager;
    // Deferred by default, including PengVIn and the explicit defer switches.
    // A host that never calls unshare starts the worker on its first
    // pthread_create. VISE_LINUX_EAGER_* above is the single-threaded opt-out.
    if (in.process_is_pengvin || in.defer_worker || in.defer_unshare)
        return PreloadBoot::Deferred;
    return PreloadBoot::Deferred;
}

// The interposer calls the real unshare first. Only a successful call has
// finished the single-thread window, so a failed unshare (EPERM / EINVAL)
// must not spawn yet — a later pthread_create still can.
[[nodiscard]] constexpr bool unshare_triggers_deferred_worker(int rc) noexcept
{
    return rc == 0;
}

// Once-gate for the deferred worker. compare-exchange claims the start;
// the thread-local depth stops the worker's own pthread_create from
// re-entering bootstrap on the same thread (that deadlocks the lifecycle mutex).
class DeferredWorkerGate {
public:
    void arm() noexcept
    {
        pending_.store(true, std::memory_order_release);
    }

    void disarm() noexcept
    {
        pending_.store(false, std::memory_order_release);
    }

    [[nodiscard]] bool pending() const noexcept
    {
        return pending_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool in_bootstrap() const noexcept
    {
        return depth() != 0;
    }

    void enter_bootstrap() noexcept
    {
        ++depth();
    }

    void leave_bootstrap() noexcept
    {
        int& slot = depth();
        if (slot > 0)
            --slot;
    }

    // True exactly once, and never while this thread is already inside bootstrap.
    [[nodiscard]] bool try_claim() noexcept
    {
        if (depth() != 0)
            return false;
        bool expected = true;
        return pending_.compare_exchange_strong(
            expected, false, std::memory_order_acq_rel, std::memory_order_acquire);
    }

private:
    // One slot per thread, shared by every gate. The process has a single
    // preload runtime, and the worker must not recurse through it.
    static int& depth() noexcept
    {
        thread_local int value = 0;
        return value;
    }

    std::atomic<bool> pending_{false};
};

} // namespace vise::linux_preload
