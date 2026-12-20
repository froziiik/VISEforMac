#include <vise.h>

namespace {

constexpr char fixture_name[] = "vise-package-fixture";
constexpr char fixture_version[] = "1.0.0";
constexpr char fixture_author[] = "VISE tests";

} // namespace

extern "C" VISE_PLUGIN_EXPORT vise_status_t VISE_CALL vise_plugin_init(
    const vise_host_api_v1* host,
    vise_plugin_info_v1* info)
{
    if (!host || !info || !vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = vise_str_view_t{fixture_name, sizeof(fixture_name) - 1u};
    info->version = vise_str_view_t{fixture_version, sizeof(fixture_version) - 1u};
    info->author = vise_str_view_t{fixture_author, sizeof(fixture_author) - 1u};
    return VISE_OK;
}
