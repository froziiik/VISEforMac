// Minimal stand-in for vise_core.dll used by the Kelvaroq hook test.
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>

#include <cwchar>
#include <cstdint>
#include <string>

namespace {
const void* mapped_base = nullptr;
std::uint64_t mapped_size = 0;
}
#ifndef VISE_FAKE_LEGACY_CORE
extern "C" __declspec(dllexport) void __cdecl vise_core_set_game_image(const void* base, std::uint64_t size)
{
    mapped_base = base;
    mapped_size = size;
}
#endif
extern "C" __declspec(dllexport) int __cdecl vise_core_bootstrap(const wchar_t* root_dir)
{
    if (root_dir == nullptr || root_dir[0] == L'\0')
        return 0;
#ifndef VISE_FAKE_LEGACY_CORE
    if (mapped_base != reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x140000000ull)) ||
        mapped_size != 0x1000)
        return 0;
#else
    (void)mapped_base;
    (void)mapped_size;
#endif
    std::wstring path = root_dir;
    if (path.back() != L'\\' && path.back() != L'/')
        path.push_back(L'\\');
    path.append(L"fake_bootstrap_called.txt");
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return 0;
    const auto size = static_cast<DWORD>(std::wcslen(root_dir) * sizeof(wchar_t));
    DWORD written = 0;
    const BOOL ok = WriteFile(file, root_dir, size, &written, nullptr);
    CloseHandle(file);
    return ok && written == size;
}
