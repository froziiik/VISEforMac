add_library(vise_compat_common STATIC
    common/compat_overlay.cpp
)
add_library(vise::compat_common ALIAS vise_compat_common)
set_target_properties(vise_compat_common PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(vise_compat_common PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/common"
)
target_link_libraries(vise_compat_common PUBLIC vise::sdk)
target_compile_features(vise_compat_common PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(vise_compat_common PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_compat_common PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(vise_compat_shvi_headers INTERFACE)
add_library(vise::compat_shvi_headers ALIAS vise_compat_shvi_headers)
target_include_directories(vise_compat_shvi_headers INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/scripthookvi/include"
)
target_link_libraries(vise_compat_shvi_headers INTERFACE
    vise::compat_common
    vise::compat_sdk
)

add_library(vise_compat_vicehook_headers INTERFACE)
add_library(vise::compat_vicehook_headers ALIAS vise_compat_vicehook_headers)
target_include_directories(vise_compat_vicehook_headers INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/vicehook/include"
)
target_link_libraries(vise_compat_vicehook_headers INTERFACE
    vise::compat_sdk
)

if(WIN32)
    add_library(vise_compat_vicehook SHARED
        vicehook/src/vh_audio.cpp
        vicehook/src/vh_pixel_textures.cpp
        vicehook/src/vicehook_dll.cpp
        vicehook/src/vicehook_keys.cpp
        vicehook/src/vicehook_flow.cpp
        vicehook/src/vicehook_pad.cpp
        vicehook/src/vicehook_raster.cpp
        vicehook/vicehook.def
    )
    add_library(vise::compat_vicehook ALIAS vise_compat_vicehook)
    set_target_properties(vise_compat_vicehook PROPERTIES
        OUTPUT_NAME "ViceHook"
        PREFIX ""
        SUFFIX ".dll"
    )
    target_include_directories(vise_compat_vicehook PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${PROJECT_SOURCE_DIR}/plugins/vise-menu/src"
    )
    execute_process(COMMAND git describe --always --dirty "--exclude=*"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
        OUTPUT_VARIABLE _vise_vicehook_revision OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(NOT _vise_vicehook_revision MATCHES "^[0-9a-f]+(-dirty)?$")
        set(_vise_vicehook_revision "unknown")
    endif()
    target_compile_definitions(vise_compat_vicehook PRIVATE
        VICEHOOK_BUILDING=1 VISE_VH_REVISION="${_vise_vicehook_revision}")
    target_link_libraries(vise_compat_vicehook
        PUBLIC
            vise::compat_vicehook_headers
        PRIVATE
            vise::compat_common
            user32
            ole32
            d2d1
            dwrite
            windowscodecs
            mfplat mfreadwrite mfuuid xaudio2
    )
    target_compile_features(vise_compat_vicehook PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_compat_vicehook PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_compat_vicehook PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(vise_compat_pixel_texture_tests tests/pixel_texture_tests.cpp)
    target_link_libraries(vise_compat_pixel_texture_tests PRIVATE vise::compat_common)
    target_compile_features(vise_compat_pixel_texture_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_compat_pixel_texture_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(vise_compat_pixel_texture_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME vise.offline.compat.pixel_textures COMMAND vise_compat_pixel_texture_tests)
    set_tests_properties(vise.offline.compat.pixel_textures PROPERTIES TIMEOUT 15)
endif()
