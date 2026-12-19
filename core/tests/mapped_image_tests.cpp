#include <vise/process_scanner.hpp>
#include <array>
#include <cstdio>
#include <cstring>
#include <windows.h>

int main()
{
    constexpr std::size_t size = 0x10000;
    auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!base) return 1;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 128;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + 128);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.TimeDateStamp = 1234;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(size);
    vise::core::Profile profile{};
    profile.pe_image_size = static_cast<uint32_t>(size);
    profile.coff_timestamp = 1234;
    const auto matches = [&](const void* ptr, uint64_t bytes) {
        return vise::core::match_mapped_pe_for_profile(ptr, bytes, profile).has_value();
    };
    bool ok = matches(base, size) && !matches(nullptr, size) && !matches(base, size - 1) &&
              !matches(reinterpret_cast<void*>(1), size) && !matches(base, UINT64_MAX);
    nt->FileHeader.TimeDateStamp = 4321;
    ok = ok && !matches(base, size);
    nt->FileHeader.TimeDateStamp = 1234;
    dos->e_lfanew = 0x7fffffff;
    ok = ok && !matches(base, size);
    dos->e_lfanew = 128;
    DWORD previous = 0;
    VirtualProtect(base, size, PAGE_NOACCESS, &previous);
    ok = ok && !matches(base, size);
    VirtualFree(base, 0, MEM_RELEASE);
    ok = ok && !matches(base, size);
    std::printf("mapped image hint validation: %s\n", ok ? "ok" : "failed");
    return ok ? 0 : 1;
}
