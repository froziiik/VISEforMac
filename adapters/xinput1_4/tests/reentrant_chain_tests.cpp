#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <cstdio>
#include <filesystem>

int main(int argc, char** argv)
{
    if (argc != 4)
        return 1;
    namespace fs = std::filesystem;
    const auto root = fs::path(argv[3]) / std::to_string(GetCurrentProcessId());
    fs::create_directories(root);
    const auto proxy_path = root / "xinput1_4.dll";
    fs::copy_file(argv[1], proxy_path);
    fs::copy_file(argv[2], root / "xinput1_4_orig.dll");
    SetEnvironmentVariableW(L"VISE_XINPUT_NO_BOOTSTRAP", L"1");
    const auto proxy = LoadLibraryW(proxy_path.c_str());
    if (!proxy)
        return 1;
    using State = DWORD(WINAPI*)(DWORD, void*);
    using Caps = DWORD(WINAPI*)(DWORD, DWORD, void*);
    const auto state = reinterpret_cast<State>(GetProcAddress(proxy, "XInputGetState"));
    const auto caps = reinterpret_cast<Caps>(GetProcAddress(proxy, "XInputGetCapabilities"));
    unsigned char buffer[32]{};
    // Loading the orig calls back into us from DllMain, and its GetState
    // export forwards back into us again. Neither path may wait or recurse.
    const DWORD result = state ? state(0, buffer) : ERROR_SUCCESS;
    const auto orig = GetModuleHandleW(L"xinput1_4_orig.dll");
    using Read = DWORD(*)();
    const auto reentry = orig ? reinterpret_cast<Read>(GetProcAddress(orig, "test_reentry_result")) : nullptr;
    const DWORD reentry_status = reentry ? reentry() : ERROR_PROC_NOT_FOUND;
    const DWORD caps_status = caps ? caps(0, 0, buffer) : ERROR_PROC_NOT_FOUND;
    const bool ok = result == ERROR_DEVICE_NOT_CONNECTED && reentry &&
                    reentry_status == ERROR_DEVICE_NOT_CONNECTED && caps_status == 0x1234u;
    FreeLibrary(proxy);
    // The orig's forwarded export can retain the proxy as a loader dependency.
    // Leave any still-mapped fixture DLL for build-directory cleanup after exit.
    std::error_code cleanup_error;
    fs::remove_all(root, cleanup_error);
    if (!ok)
        std::fprintf(stderr, "reentrant orig chain failed: state=%lu reentry=%lu caps=%lu\n",
                     static_cast<unsigned long>(result), static_cast<unsigned long>(reentry_status),
                     static_cast<unsigned long>(caps_status));
    return ok ? 0 : 1;
}
