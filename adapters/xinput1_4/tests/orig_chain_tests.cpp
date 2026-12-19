#include "../orig_chain.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int fail(const char* msg)
{
    std::fprintf(stderr, "vise_xinput_orig_chain_tests FAIL: %s\n", msg);
    return 1;
}

void put_u16(std::vector<std::uint8_t>& image, std::size_t offset, std::uint16_t value)
{
    image[offset] = static_cast<std::uint8_t>(value & 0xffu);
    image[offset + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
}

void put_u32(std::vector<std::uint8_t>& image, std::size_t offset, std::uint32_t value)
{
    image[offset] = static_cast<std::uint8_t>(value & 0xffu);
    image[offset + 1u] = static_cast<std::uint8_t>((value >> 8) & 0xffu);
    image[offset + 2u] = static_cast<std::uint8_t>((value >> 16) & 0xffu);
    image[offset + 3u] = static_cast<std::uint8_t>((value >> 24) & 0xffu);
}

std::vector<std::uint8_t> utf16_le(const char* text, bool odd_align)
{
    std::vector<std::uint8_t> out;
    if (odd_align) {
        out.push_back(0x11u);
    }
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        out.push_back(static_cast<std::uint8_t>(*cursor));
        out.push_back(0u);
    }
    return out;
}

// Minimal PE32+ whose export table the scanner can walk. Not a loadable image.
std::vector<std::uint8_t> pe_with_export(const char* export_name)
{
    const std::string name = export_name;
    std::vector<std::uint8_t> edata(64u + name.size() + 1u, 0u);
    put_u32(edata, 16u, 1u); // Base
    put_u32(edata, 20u, 1u); // NumberOfFunctions
    put_u32(edata, 24u, 1u); // NumberOfNames
    put_u32(edata, 28u, 0x2028u);
    put_u32(edata, 32u, 0x202Cu);
    put_u32(edata, 36u, 0x2030u);
    put_u32(edata, 0x28u, 0x1000u); // function RVA
    put_u32(edata, 0x2Cu, 0x2032u); // name RVA
    const std::size_t name_at = 0x32u;
    std::memcpy(edata.data() + name_at, name.data(), name.size());

    const std::size_t raw_size = ((edata.size() + 0x1ffu) / 0x200u) * 0x200u;
    std::vector<std::uint8_t> image(0x200u + raw_size, 0u);
    image[0] = 'M';
    image[1] = 'Z';
    put_u32(image, 0x3Cu, 0x80u);
    image[0x80] = 'P';
    image[0x81] = 'E';
    put_u16(image, 0x84u, 0x8664u);
    put_u16(image, 0x86u, 1u);
    put_u16(image, 0x94u, 240u);
    put_u16(image, 0x96u, 0x2022u);
    put_u16(image, 0x98u, 0x020Bu);
    put_u32(image, 0x98u + 56u, 0x3000u);
    put_u32(image, 0x98u + 60u, 0x200u);
    put_u32(image, 0x98u + 108u, 16u);
    put_u32(image, 0x98u + 112u, 0x2000u);
    put_u32(image, 0x98u + 116u, static_cast<std::uint32_t>(edata.size()));

    const std::size_t section = 0x98u + 240u;
    std::memcpy(image.data() + section, ".edata", 6u);
    put_u32(image, section + 8u, static_cast<std::uint32_t>(edata.size()));
    put_u32(image, section + 12u, 0x2000u);
    put_u32(image, section + 16u, static_cast<std::uint32_t>(raw_size));
    put_u32(image, section + 20u, 0x200u);
    put_u32(image, section + 36u, 0x40000040u);
    std::memcpy(image.data() + 0x200u, edata.data(), edata.size());
    return image;
}

} // namespace

int main()
{
    using vise::xinput::OrigCandidate;
    using vise::xinput::choose_real_xinput;
    using vise::xinput::export_name_is_vise_xinput;
    using vise::xinput::image_has_vise_xinput_export;
    using vise::xinput::image_has_vise_xinput_marker;
    using vise::xinput::image_is_vise_xinput;
    using vise::xinput::kChainOrig;
    using vise::xinput::kChainRefusedVise;
    using vise::xinput::kChainSystem32;

    if (export_name_is_vise_xinput("vise_xinput_proxy_marker", 25u) != true)
        return fail("export prefix must match vise_xinput_");
    if (export_name_is_vise_xinput("VISE_XINPUT_set_virtual_pad", 27u) != true)
        return fail("export prefix is case-insensitive");
    if (export_name_is_vise_xinput("XInputGetState", 14u) ||
        export_name_is_vise_xinput("vise_xinput", 11u) ||
        export_name_is_vise_xinput("vise_proxy_marker", 17u))
        return fail("unrelated export names are not VISE xinput markers");

    const std::uint8_t foreign[] = {'F', 'O', 'R', 'E', 'I', 'G', 'N'};
    if (image_is_vise_xinput(foreign, sizeof(foreign)) ||
        image_is_vise_xinput(nullptr, 0u) ||
        image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>("xinput1_4.dll"), 13u))
        return fail("foreign buffers must not look like VISE");

    const auto ascii_prefix = std::string("xx") + "vise_xinput_set_virtual_pad";
    if (!image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>(ascii_prefix.data()), ascii_prefix.size()))
        return fail("ASCII vise_xinput_ must be detected");
    if (!image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>("VISE_XINPUT"), 11u))
        return fail("ASCII VISE_XINPUT must be detected");
    if (!image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>("VISE_XINPUT_NO_BOOTSTRAP"), 24u))
        return fail("VISE_XINPUT_NO_BOOTSTRAP contains the VISE_XINPUT marker");
    if (!image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>("prefix vise_core.dll suffix"), 26u))
        return fail("ASCII vise_core.dll must be detected");
    if (image_has_vise_xinput_marker(reinterpret_cast<const std::uint8_t*>("vise_proxy_marker"), 17u))
        return fail("vise_proxy_ alone is not a marker");

    const std::vector<std::uint8_t> wide_core = utf16_le("ViSe_CoRe.DLL", true);
    const std::vector<std::uint8_t> wide_prefix = utf16_le("VISE_XINPUT_", true);
    const std::vector<std::uint8_t> wide_exact = utf16_le("VISE_XINPUT", false);
    if (!image_has_vise_xinput_marker(wide_core.data(), wide_core.size()) ||
        !image_has_vise_xinput_marker(wide_prefix.data(), wide_prefix.size()) ||
        !image_has_vise_xinput_marker(wide_exact.data(), wide_exact.size()))
        return fail("UTF-16LE historical markers must be detected");
    if (!image_is_vise_xinput(wide_core.data(), wide_core.size()))
        return fail("a UTF-16 vise_core.dll blob with no export table is still VISE");

    const std::vector<std::uint8_t> plain = pe_with_export("XInputGetState");
    const std::vector<std::uint8_t> marked = pe_with_export("vise_xinput_proxy_marker");
    if (image_has_vise_xinput_export(plain.data(), plain.size()) || image_is_vise_xinput(plain.data(), plain.size()))
        return fail("a PE that only exports XInputGetState is not VISE");
    if (!image_has_vise_xinput_export(marked.data(), marked.size()) ||
        !image_is_vise_xinput(marked.data(), marked.size()))
        return fail("a vise_xinput_ export must identify a VISE proxy");

    OrigCandidate missing;
    if (choose_real_xinput(missing) != kChainSystem32)
        return fail("a missing orig chains to System32");
    OrigCandidate foreign_orig;
    foreign_orig.present = true;
    if (choose_real_xinput(foreign_orig) != kChainOrig)
        return fail("a proven non-VISE orig is chained");
    OrigCandidate vise_orig = foreign_orig;
    vise_orig.vise = true;
    OrigCandidate self_orig = foreign_orig;
    self_orig.same_as_self = true;
    OrigCandidate unread = foreign_orig;
    unread.scan_failed = true;
    if (choose_real_xinput(vise_orig) != kChainRefusedVise ||
        choose_real_xinput(self_orig) != kChainRefusedVise ||
        choose_real_xinput(unread) != kChainRefusedVise)
        return fail("VISE, self, and unscanned orig images are refused");
    OrigCandidate absent_flag;
    absent_flag.vise = true;
    if (choose_real_xinput(absent_flag) != kChainSystem32)
        return fail("a VISE flag without a file still uses System32");

    std::printf("vise_xinput_orig_chain_tests: all checks passed\n");
    return 0;
}
