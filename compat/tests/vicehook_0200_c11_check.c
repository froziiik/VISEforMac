#include <vise/compat/vicehook_v020.h>
#include <stddef.h>

_Static_assert(VH_STREAM_CLIP_DICTIONARY == 67u, "VH_STREAM_CLIP_DICTIONARY ABI value");
_Static_assert(sizeof(VhAtlasPlace) == 28u, "VhAtlasPlace ABI layout");
_Static_assert(offsetof(VhAtlasPlace, originX) == 16u, "VhAtlasPlace::originX offset");
_Static_assert(offsetof(VhAtlasPlace, advance) == 24u, "VhAtlasPlace::advance offset");
_Static_assert(sizeof(VhStreamFile) == 280u, "VhStreamFile ABI layout");
_Static_assert(offsetof(VhStreamFile, hash) == 256u, "VhStreamFile::hash offset");
_Static_assert(offsetof(VhStreamFile, type) == 260u, "VhStreamFile::type offset");
_Static_assert(offsetof(VhStreamFile, key) == 264u, "VhStreamFile::key offset");
_Static_assert(offsetof(VhStreamFile, index) == 272u, "VhStreamFile::index offset");
_Static_assert(offsetof(VhStreamFile, flags) == 276u, "VhStreamFile::flags offset");

int vise_vicehook_0200_c11_check(void)
{
    return VH_STREAM_CLIP_DICTIONARY == 67u && sizeof(VhAtlasPlace) == 28u && sizeof(VhStreamFile) == 280u;
}
