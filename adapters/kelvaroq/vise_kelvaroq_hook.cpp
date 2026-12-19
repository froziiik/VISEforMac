// Kelvaroq script hook that bootstraps VISE Core.
//
// Kelvaroq loads this DLL as a script hook and calls kelvaroq_on_title_mapped
// after mapping the game executable (before its first code). VISE Core, its
// profiles and plugins live beside this DLL; see docs/mods.md in Kelvaroq.

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>

#include <mutex>
#include <cstdint>
#include <cstdio>
#include <string>

namespace {

struct KelvaroqTitleInfo {
    std::uint32_t struct_size;
    std::uint32_t version;
    void* image_base;
    std::uint64_t image_size;
    const wchar_t* exe_path;
};

// ABI contract from Kelvaroq docs/mods.md section 3.
static_assert(sizeof(KelvaroqTitleInfo) == 32, "KelvaroqTitleInfo layout changed");

using ViseCoreBootstrapFn = int(__cdecl*)(const wchar_t* root_dir);
using ViseCoreSetGameImageFn = void(__cdecl*)(const void*, std::uint64_t);

HMODULE g_self_module = nullptr;

std::wstring module_directory(HMODULE module)
{
    std::wstring path(260, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return {};
        if (len < path.size()) {
            path.resize(len);
            break;
        }
        if (path.size() >= 32768)
            return {};
        path.resize(path.size() * 2);
    }
    const std::size_t sep = path.find_last_of(L"\\/");
    if (sep == std::wstring::npos)
        return {};
    if (sep == 2 && path[1] == L':')
        path.resize(3);
    else
        path.resize(sep);
    return path;
}

std::string utf16_to_utf8(const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

void append_log(const std::wstring& dir, const std::string& line)
{
    if (dir.empty())
        return;
    std::wstring path = dir;
    if (path.back() != L'\\' && path.back() != L'/')
        path.push_back(L'\\');
    path.append(L"vise-kelvaroq.log");
    const std::string text = line + "\r\n";
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
    CloseHandle(file);
}

int start_core(const KelvaroqTitleInfo& info)
{
    const std::wstring root_dir = module_directory(g_self_module);
    if (root_dir.empty())
        return 1;

    std::wstring core_path = root_dir;
    if (core_path.back() != L'\\' && core_path.back() != L'/')
        core_path.push_back(L'\\');
    core_path.append(L"vise_core.dll");

    const HMODULE core = LoadLibraryExW(core_path.c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (core == nullptr) {
        append_log(root_dir, "refused: LoadLibraryExW(vise_core.dll) failed, error=" +
                                 std::to_string(GetLastError()) + " core_path=" +
                                 utf16_to_utf8(core_path));
        return 3;
    }

    const auto bootstrap_fn =
        reinterpret_cast<ViseCoreBootstrapFn>(reinterpret_cast<void*>(
            GetProcAddress(core, "vise_core_bootstrap")));
    if (bootstrap_fn == nullptr) {
        FreeLibrary(core);
        append_log(root_dir, "refused: vise_core.dll has no vise_core_bootstrap export");
        return 4;
    }

    char base_hex[32]{};
    std::snprintf(base_hex, sizeof(base_hex), "0x%llX",
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(info.image_base)));
    append_log(root_dir, std::string("title mapped: base=") + base_hex +
                             " size=" + std::to_string(info.image_size) +
                             " root=" + utf16_to_utf8(root_dir));

    const auto set_image = reinterpret_cast<ViseCoreSetGameImageFn>(reinterpret_cast<void*>(
        GetProcAddress(core, "vise_core_set_game_image")));
    if (set_image)
        set_image(info.image_base, info.image_size);
    const int bootstrap_result = bootstrap_fn(root_dir.c_str());
    if (bootstrap_result != 1) {
        FreeLibrary(core);
        append_log(root_dir, "refused: vise_core_bootstrap returned " +
                                 std::to_string(bootstrap_result));
        return 2;
    }
    append_log(root_dir, "vise_core bootstrap started");
    return 0;
}

} // namespace

extern "C" __declspec(dllexport) std::int32_t __cdecl
kelvaroq_on_title_mapped(const KelvaroqTitleInfo* info) noexcept
{
    if (!info || info->struct_size < sizeof(KelvaroqTitleInfo) || info->version != 1)
        return 1;

    // Keep the result of the one bootstrap attempt, including failures.
    static std::once_flag once;
    static int result = 1;
    try {
        std::call_once(once, [info] { result = start_core(*info); });
    } catch (...) {
        return 1;
    }
    return result;
}

// Core owns a worker thread. Keep it loaded for the process lifetime and
// never wait for its shutdown while holding the Windows loader lock.
BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
        g_self_module = hinst;
    return TRUE;
}
