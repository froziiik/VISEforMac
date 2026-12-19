#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif

#include <vise/core_runtime.h>

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern char** environ;

#if !defined(__SANITIZE_ADDRESS__)
namespace {

int g_failures = 0;

template <typename FnPtr>
FnPtr resolve_default(const char* name)
{
    dlerror();
    void* raw = dlsym(RTLD_DEFAULT, name);
    FnPtr fn = nullptr;
    if (raw != nullptr)
        std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

int count_threads()
{
    std::ifstream in("/proc/self/status");
    if (!in.is_open())
        return -1;
    std::string line;
    while (std::getline(in, line)) {
        constexpr std::string_view prefix = "Threads:";
        if (line.size() < prefix.size() || std::string_view(line).substr(0, prefix.size()) != prefix)
            continue;
        std::size_t i = prefix.size();
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
            ++i;
        if (i >= line.size() || line[i] < '0' || line[i] > '9')
            return -1;
        int value = 0;
        while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
            value = value * 10 + (line[i] - '0');
            ++i;
        }
        return value;
    }
    return -1;
}

int read_state()
{
    using GetStatusFn = int (VISE_CALL*)(vise_core_status_info_t*);
    const GetStatusFn get_status = resolve_default<GetStatusFn>("vise_core_get_status");
    if (get_status == nullptr)
        return -1;
    vise_core_status_info_t info{};
    info.size = static_cast<uint32_t>(sizeof(info));
    if (get_status(&info) != 1)
        return -1;
    return info.state;
}

int fail_child(const char* what)
{
    std::fprintf(stderr, "[FAIL] %s (threads=%d state=%d)\n", what, count_threads(), read_state());
    return 1;
}

extern "C" void* vise_deferred_probe_thread(void*)
{
    return nullptr;
}

int join_probe_thread()
{
    pthread_t thread{};
    const int rc = pthread_create(&thread, nullptr, vise_deferred_probe_thread, nullptr);
    if (rc != 0) {
        std::fprintf(stderr, "[FAIL] pthread_create returned %d\n", rc);
        return -1;
    }
    const int join_rc = pthread_join(thread, nullptr);
    if (join_rc != 0) {
        std::fprintf(stderr, "[FAIL] pthread_join returned %d\n", join_rc);
        return -1;
    }
    return 0;
}

int run_child(const char* mode)
{
    // Before any interposer trigger: the constructor must not have spawned.
    const int threads_at_main = count_threads();

    if (std::strcmp(mode, "idle") == 0 || std::strcmp(mode, "pengvin-idle") == 0) {
        if (threads_at_main != 1)
            return fail_child("expected Threads: 1 at main before unshare/pthread_create");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("deferred constructor left the runtime running");
        return 0;
    }

    if (std::strcmp(mode, "eager") == 0 || std::strcmp(mode, "pengvin-eager") == 0) {
        if (threads_at_main < 2)
            return fail_child("eager constructor did not spawn the worker");
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("eager bootstrap did not reach WAITING_FOR_IMAGE");
        return 0;
    }

    if (std::strcmp(mode, "pthread") == 0) {
        if (threads_at_main != 1)
            return fail_child("expected Threads: 1 before pthread_create");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("runtime started before pthread_create");
        if (join_probe_thread() != 0)
            return 1;
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("pthread_create did not start the deferred worker");
        return 0;
    }

    if (std::strcmp(mode, "unshare-ok") == 0) {
        if (threads_at_main != 1)
            return fail_child("expected Threads: 1 before unshare");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("runtime started before unshare");
        if (unshare(0) != 0) {
            if (errno == EPERM || errno == ENOSYS)
                return 0;
            return fail_child("unshare(0) failed");
        }
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("successful unshare did not start the deferred worker");
        if (join_probe_thread() != 0)
            return 1;
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("pthread_create after unshare changed runtime state");
        return 0;
    }

    if (std::strcmp(mode, "unshare-fail") == 0) {
        if (threads_at_main != 1)
            return fail_child("expected Threads: 1 before failed unshare");
        if (unshare(-1) == 0)
            return fail_child("unshare(-1) unexpectedly succeeded");
        if (count_threads() != 1)
            return fail_child("failed unshare spawned a thread");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("failed unshare started the deferred worker");
        return 0;
    }

    if (std::strcmp(mode, "disable-pthread") == 0) {
        if (threads_at_main != 1)
            return fail_child("VISE_LINUX_DISABLE spawned a thread");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("VISE_LINUX_DISABLE did not stay dormant");
        if (join_probe_thread() != 0)
            return 1;
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("pthread_create started the worker while disabled");
        return 0;
    }

    if (std::strcmp(mode, "explicit") == 0) {
        if (threads_at_main != 1)
            return fail_child("expected Threads: 1 before explicit bootstrap");
        if (read_state() != VISE_CORE_STOPPED)
            return fail_child("runtime started before explicit bootstrap");
        using BootstrapFn = int (VISE_CALL*)(const char*);
        const BootstrapFn bootstrap = resolve_default<BootstrapFn>("vise_core_bootstrap_utf8");
        if (bootstrap == nullptr)
            return fail_child("vise_core_bootstrap_utf8 missing");
        const char* root = std::getenv("VISE_ROOT_DIR");
        if (root == nullptr || root[0] == '\0')
            return fail_child("VISE_ROOT_DIR missing");
        if (bootstrap(root) != 1)
            return fail_child("explicit bootstrap failed");
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("explicit bootstrap did not reach WAITING_FOR_IMAGE");
        if (join_probe_thread() != 0)
            return 1;
        if (read_state() != VISE_CORE_WAITING_FOR_IMAGE)
            return fail_child("pthread_create after explicit bootstrap changed state");
        return 0;
    }

    std::fprintf(stderr, "[FAIL] unknown child mode '%s'\n", mode);
    return 1;
}

bool managed_env_key(std::string_view entry)
{
    constexpr std::string_view keys[] = {
        "LD_PRELOAD",
        "VISE_LINUX_DISABLE",
        "VISE_LINUX_DEFER_WORKER",
        "VISE_LINUX_DEFER_UNSHARE",
        "VISE_LINUX_EAGER_WORKER",
        "VISE_LINUX_EAGER_INIT",
        "VISE_LINUX_TARGET_COMM",
        "VISE_ROOT_DIR",
    };
    for (const std::string_view key : keys) {
        if (entry.size() > key.size() &&
            entry.substr(0, key.size()) == key &&
            entry[key.size()] == '=') {
            return true;
        }
    }
    return false;
}

std::string merged_preload(const std::string& so_path)
{
    const char* existing = std::getenv("LD_PRELOAD");
    if (existing == nullptr || existing[0] == '\0')
        return so_path;
    const std::string_view cur(existing);
    const std::string_view needle(so_path);
    std::size_t start = 0u;
    while (start <= cur.size()) {
        const std::size_t end = cur.find(':', start);
        const std::size_t stop = (end == std::string_view::npos) ? cur.size() : end;
        if (cur.substr(start, stop - start) == needle)
            return std::string(existing);
        if (end == std::string_view::npos)
            break;
        start = end + 1u;
    }
    return so_path + ":" + existing;
}

struct SpawnRequest {
    std::filesystem::path exe;
    const char* mode = nullptr;
    const char* disable = nullptr;
    const char* eager_worker = nullptr;
    const char* eager_init = nullptr;
    const char* defer_worker = nullptr;
    bool with_root = false;
};

bool spawn_case(const SpawnRequest& req,
                const std::filesystem::path& so_path,
                const std::filesystem::path& root)
{
    std::vector<std::string> storage;
    if (environ != nullptr) {
        for (char** it = environ; *it != nullptr; ++it) {
            const std::string_view entry(*it);
            if (!managed_env_key(entry))
                storage.emplace_back(*it);
        }
    }
    storage.push_back("LD_PRELOAD=" + merged_preload(so_path.string()));
    if (req.with_root)
        storage.push_back("VISE_ROOT_DIR=" + root.string());
    if (req.disable != nullptr)
        storage.push_back(std::string("VISE_LINUX_DISABLE=") + req.disable);
    if (req.eager_worker != nullptr)
        storage.push_back(std::string("VISE_LINUX_EAGER_WORKER=") + req.eager_worker);
    if (req.eager_init != nullptr)
        storage.push_back(std::string("VISE_LINUX_EAGER_INIT=") + req.eager_init);
    if (req.defer_worker != nullptr)
        storage.push_back(std::string("VISE_LINUX_DEFER_WORKER=") + req.defer_worker);

    std::vector<char*> envp;
    envp.reserve(storage.size() + 1u);
    for (std::string& entry : storage)
        envp.push_back(entry.data());
    envp.push_back(nullptr);

    std::string arg0 = req.exe.string();
    std::string arg1 = "--child";
    std::string arg2 = req.mode != nullptr ? req.mode : "";
    char* argv[] = {arg0.data(), arg1.data(), arg2.data(), nullptr};

    pid_t pid = 0;
    const int spawned = posix_spawn(&pid, arg0.c_str(), nullptr, nullptr, argv, envp.data());
    if (spawned != 0) {
        std::fprintf(stderr, "[FAIL] posix_spawn %s (%s): %s\n",
                     req.mode,
                     arg0.c_str(),
                     std::strerror(spawned));
        ++g_failures;
        return false;
    }

    int status = 0;
    for (;;) {
        const pid_t waited = ::waitpid(pid, &status, 0);
        if (waited < 0 && errno == EINTR)
            continue;
        if (waited != pid) {
            std::fprintf(stderr, "[FAIL] waitpid %s: %s\n", req.mode, std::strerror(errno));
            ++g_failures;
            return false;
        }
        break;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "[FAIL] child %s status=0x%x (disable=%s eager_worker=%s eager_init=%s defer=%s)\n",
                     req.mode,
                     status,
                     req.disable != nullptr ? req.disable : "-",
                     req.eager_worker != nullptr ? req.eager_worker : "-",
                     req.eager_init != nullptr ? req.eager_init : "-",
                     req.defer_worker != nullptr ? req.defer_worker : "-");
        ++g_failures;
        return false;
    }
    std::printf("ok %s\n", req.mode);
    return true;
}

std::filesystem::path self_executable()
{
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec || exe.empty())
        return {};
    return exe;
}

} // namespace
#endif

int main(int argc, char** argv)
{
#if defined(__SANITIZE_ADDRESS__)
    (void)argc;
    (void)argv;
    std::printf("vise_linux_deferred_worker_test: skipped LD_PRELOAD subprocess matrix under ASan\n");
    return 0;
#else
    if (argc >= 3 && argv[1] != nullptr && std::strcmp(argv[1], "--child") == 0 &&
        argv[2] != nullptr) {
        return run_child(argv[2]);
    }

    if (argc < 2 || argv[1] == nullptr || argv[1][0] == '\0') {
        std::fprintf(stderr, "usage: %s <path-to-libvise_core.so>\n",
                     argc > 0 && argv[0] != nullptr ? argv[0] : "vise_linux_deferred_worker_test");
        return 2;
    }

    std::error_code ec;
    const std::filesystem::path so_path = std::filesystem::absolute(argv[1], ec);
    if (ec || so_path.empty() || !std::filesystem::is_regular_file(so_path, ec)) {
        std::fprintf(stderr, "[FAIL] libvise_core.so not found: %s\n", argv[1]);
        return 1;
    }

    const std::filesystem::path self = self_executable();
    if (self.empty()) {
        std::fprintf(stderr, "[FAIL] could not read /proc/self/exe\n");
        return 1;
    }

    const auto stamp = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::filesystem::path temp =
        std::filesystem::temp_directory_path(ec) /
        ("vise_linux_defer_" + std::to_string(static_cast<long long>(::getpid())) + "_" +
         std::to_string(stamp));
    if (ec || !std::filesystem::create_directories(temp / "root", ec) || ec) {
        std::fprintf(stderr, "[FAIL] could not create temp root\n");
        return 1;
    }
    const std::filesystem::path root = temp / "root";
    const std::filesystem::path pengvin_exe = temp / "pengvin";
    std::filesystem::copy_file(self, pengvin_exe, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        std::fprintf(stderr, "[FAIL] could not copy probe to pengvin\n");
        std::filesystem::remove_all(temp, ec);
        return 1;
    }
    std::filesystem::permissions(pengvin_exe,
                                 std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
                                     std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
                                     std::filesystem::perms::others_exec,
                                 std::filesystem::perm_options::add,
                                 ec);

    const SpawnRequest cases[] = {
        {self, "idle", nullptr, nullptr, nullptr, nullptr, false},
        {self, "eager", nullptr, "1", nullptr, nullptr, true},
        {self, "eager", nullptr, nullptr, "1", nullptr, true},
        {self, "pthread", nullptr, nullptr, nullptr, "1", true},
        {self, "unshare-ok", nullptr, nullptr, nullptr, nullptr, true},
        {self, "unshare-fail", nullptr, nullptr, nullptr, nullptr, false},
        {self, "disable-pthread", "1", nullptr, nullptr, nullptr, false},
        {self, "explicit", nullptr, nullptr, nullptr, "1", true},
        {pengvin_exe, "pengvin-idle", nullptr, nullptr, nullptr, nullptr, false},
        {pengvin_exe, "pengvin-eager", nullptr, "1", nullptr, nullptr, true},
    };

    for (const SpawnRequest& req : cases)
        spawn_case(req, so_path, root);

    std::filesystem::remove_all(temp, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_linux_deferred_worker_test: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("vise_linux_deferred_worker_test: all checks passed\n");
    return 0;
#endif
}
