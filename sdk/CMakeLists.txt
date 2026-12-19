include(CMakePackageConfigHelpers)

add_library(vise_sdk INTERFACE)
add_library(vise::sdk ALIAS vise_sdk)
set_target_properties(vise_sdk PROPERTIES EXPORT_NAME sdk)
target_include_directories(vise_sdk INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>"
)

add_library(vise_sdk_cpp INTERFACE)
add_library(vise::sdk_cpp ALIAS vise_sdk_cpp)
set_target_properties(vise_sdk_cpp PROPERTIES EXPORT_NAME sdk_cpp)
target_link_libraries(vise_sdk_cpp INTERFACE vise::sdk)
target_compile_features(vise_sdk_cpp INTERFACE cxx_std_20)

add_library(vise_luau_host_api INTERFACE)
add_library(vise::luau_host_api ALIAS vise_luau_host_api)
set_target_properties(vise_luau_host_api PROPERTIES EXPORT_NAME luau_host_api)
target_include_directories(vise_luau_host_api INTERFACE
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/plugins/luau/include>"
    "$<INSTALL_INTERFACE:include>"
)
target_link_libraries(vise_luau_host_api INTERFACE vise::sdk)

add_library(vise_compat_sdk INTERFACE)
add_library(vise::compat_sdk ALIAS vise_compat_sdk)
set_target_properties(vise_compat_sdk PROPERTIES EXPORT_NAME compat_sdk)
target_include_directories(vise_compat_sdk INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/compat>"
    "$<INSTALL_INTERFACE:include/compat>"
)
target_link_libraries(vise_compat_sdk INTERFACE vise::sdk_cpp)

set(sdk_cmake_dir lib/cmake/VISE)
configure_package_config_file(VISEConfig.cmake.in VISEConfig.cmake
    INSTALL_DESTINATION "${sdk_cmake_dir}"
)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/VISEConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMinorVersion
    ARCH_INDEPENDENT
)
install(TARGETS vise_sdk vise_sdk_cpp vise_luau_host_api vise_compat_sdk EXPORT VISETargets)
install(EXPORT VISETargets NAMESPACE vise:: DESTINATION "${sdk_cmake_dir}")
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/VISEConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/VISEConfigVersion.cmake"
    DESTINATION "${sdk_cmake_dir}"
)
install(FILES
    include/vise.h
    include/vise.hpp
    include/vise_natives.hpp
    include/vise_startup_vfs.h
    include/vise_game.hpp
    include/vise_story.hpp
    include/vise_builtins.hpp
    "${PROJECT_SOURCE_DIR}/plugins/luau/include/vise_luau.h"
    DESTINATION include
)
install(DIRECTORY compat/ DESTINATION include/compat)
# vise_luau.h includes <vise/game_ui.hpp> (a C ABI header).
install(FILES "${PROJECT_SOURCE_DIR}/core/include/vise/game_ui.hpp" DESTINATION include/vise)
install(FILES
    examples/consumer/CMakeLists.txt
    examples/consumer/plugin.c
    examples/consumer/plugin.cpp
    DESTINATION examples/sdk-consumer
)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION licenses RENAME VISE.txt)
install(FILES "${PROJECT_SOURCE_DIR}/docs/licenses/vicehook.txt" DESTINATION licenses)
