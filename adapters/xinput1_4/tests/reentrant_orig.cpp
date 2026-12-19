#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#ifdef _MSC_VER
#pragma comment(linker, "/export:XInputGetState=xinput1_4.XInputGetState")
#endif

namespace {
DWORD reentry_result = ERROR_SUCCESS;
}

extern "C" DWORD test_reentry_result() { return reentry_result; }
extern "C" DWORD WINAPI test_get_capabilities(DWORD, DWORD, void*) { return 0x1234u; }

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        const auto proxy = GetModuleHandleW(L"xinput1_4.dll");
        using GetState = DWORD(WINAPI*)(DWORD, void*);
        const auto state = proxy ? reinterpret_cast<GetState>(GetProcAddress(proxy, "XInputGetState")) : nullptr;
        if (state) {
            unsigned char buffer[16]{};
            reentry_result = state(0, buffer);
        }
    }
    return TRUE;
}
