#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v010.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace {
std::array<std::atomic<SHORT>, 256> physical{};
HWND window = nullptr;
bool searching = true;
int letters = 0;
int releases = 0;

SHORT WINAPI physical_key(int vk)
{
    return vk >= 0 && vk < 256 ? physical[static_cast<std::size_t>(vk)].load() : 0;
}
HWND WINAPI foreground() { return window; }

struct ImportPatch {
    void** slot = nullptr;
    void* original = nullptr;
    bool install(HMODULE module, const char* name, void* replacement)
    {
        auto* base = reinterpret_cast<unsigned char*>(module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        const auto rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + rva);
        for (; desc->Name; ++desc) {
            if (!desc->OriginalFirstThunk)
                continue;
            auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
            auto* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
            for (; names->u1.AddressOfData; ++names, ++iat) {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                    continue;
                const auto* import = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (std::strcmp(import->Name, name) != 0)
                    continue;
                slot = reinterpret_cast<void**>(&iat->u1.Function);
                original = *slot;
                DWORD old = 0;
                if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
                    return false;
                *slot = replacement;
                DWORD ignored = 0;
                VirtualProtect(slot, sizeof(void*), old, &ignored);
                return true;
            }
        }
        return false;
    }
    ~ImportPatch()
    {
        if (!slot || !original)
            return;
        DWORD old = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
            *slot = original;
            DWORD ignored = 0;
            VirtualProtect(slot, sizeof(void*), old, &ignored);
        }
    }
};

void handler(DWORD vk, WORD, BYTE, BOOL, BOOL, BOOL, BOOL up)
{
    if (up) { ++releases; return; }
    if (vk == 'A') {
        char text[16]{};
        if (keyToText(vk, text, sizeof(text)) > 0)
            ++letters;
    } else if (vk == VK_BACK) {
        --letters;
    } else if (vk == VK_ESCAPE || vk == VK_RETURN) {
        searching = false;
    }
}
void search_script()
{
    while (searching) {
        blockGameInput(VH_BLOCK_KEYBOARD);
        WAIT(0);
    }
}
}

int test_vicehook_keyboard_search()
{
    const auto dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t path[MAX_PATH]{};
    if (!dll || !GetModuleFileNameW(dll, path, MAX_PATH))
        return 1;
    struct Window {
        Window() { window = CreateWindowExW(0, L"STATIC", L"keyboard fixture", 0, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr); }
        ~Window() { DestroyWindow(window); window = nullptr; }
    } hidden;
    if (!window)
        return 1;
    vise::offline::Core core(nullptr, nullptr, true);
    vise::compat::ViceHookHostAttachment attachment(core);
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 1u;
    if (!attachment.attach_from_path(path, &services))
        return 1;
    ImportPatch keys, focus;
    if (!keys.install(dll, "GetAsyncKeyState", reinterpret_cast<void*>(&physical_key)) ||
        !focus.install(dll, "GetForegroundWindow", reinterpret_cast<void*>(&foreground)))
        return 1;
    keyboardHandlerRegister(&handler);
    const auto module = reinterpret_cast<HMODULE>(&search_script);
    int failures = 0;
    const auto check = [&](bool ok) { if (!ok) ++failures; };
    const auto tick = [&] { check(core.dispatch(0.016) == VISE_OK); };
    const auto press = [&](int vk) {
        physical[static_cast<std::size_t>(vk)].store(static_cast<SHORT>(0x8000u));
        tick();
        Sleep(35);
        tick();
    };
    const auto release = [&](int vk) {
        physical[static_cast<std::size_t>(vk)].store(0);
        tick();
    };
    // Establish a real WndProc source first. The text guard subsequently eats
    // every WM_KEY*/WM_CHAR; only unfiltered ViceHook polling can see input.
    check(core.dispatch_key(VK_F4, true, 0) == VISE_OK);
    check(core.dispatch_key(VK_F4, false, 0) == VISE_OK);
    tick();
    for (int close : {VK_ESCAPE, VK_RETURN}) {
        searching = true;
        letters = 0;
        releases = 0;
        scriptRegister(module, &search_script);
        tick();
        check(attachment.control().key_blocked('A') == 1);
        press('A');
        check(letters == 1);
        release('A');
        press(VK_BACK);
        check(letters == 0);
        release(VK_BACK);
        check(releases >= 2);
        press(close);
        check(!searching);
        check(attachment.control().key_blocked('A') == 0);
        release(close);
        scriptUnregister(module);
        tick();
    }
    keyboardHandlerUnregister(&handler);
    if (failures)
        std::fprintf(stderr, "keyboard search: %d failures\n", failures);
    return failures ? 1 : 0;
}
