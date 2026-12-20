file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/core_test_paths.hpp"
    CONTENT "#pragma once\nconstexpr auto repo_profiles_dir = u8R\"vise(${PROJECT_SOURCE_DIR}/profiles)vise\";\n")

add_executable(vise_core_reliability_tests
    core_reliability_tests.cpp
    core_runtime_c11_check.c
)
target_include_directories(vise_core_reliability_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
target_link_libraries(vise_core_reliability_tests PRIVATE vise::offline_core)
target_compile_features(vise_core_reliability_tests PRIVATE c_std_11 cxx_std_20)

if(MSVC)
    target_compile_options(vise_core_reliability_tests PRIVATE
        /W4 $<$<COMPILE_LANGUAGE:CXX>:/permissive-> /utf-8)
else()
    target_compile_options(vise_core_reliability_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.reliability COMMAND vise_core_reliability_tests)
set_tests_properties(vise.core.reliability PROPERTIES TIMEOUT 15)

add_executable(vise_program_task_cache_tests
    program_task_cache_tests.cpp
)
target_link_libraries(vise_program_task_cache_tests PRIVATE vise::offline_core)
target_compile_features(vise_program_task_cache_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_program_task_cache_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_program_task_cache_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.program_task_cache COMMAND vise_program_task_cache_tests)
set_tests_properties(vise.core.program_task_cache PROPERTIES TIMEOUT 15)

add_executable(vise_ped_spawn_tests
    ped_spawn_tests.cpp
)
target_link_libraries(vise_ped_spawn_tests PRIVATE vise::offline_core)
target_compile_features(vise_ped_spawn_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_ped_spawn_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_ped_spawn_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.ped_spawn COMMAND vise_ped_spawn_tests)
set_tests_properties(vise.core.ped_spawn PROPERTIES TIMEOUT 15)

add_executable(vise_object_spawn_tests
    object_spawn_tests.cpp
)
target_link_libraries(vise_object_spawn_tests PRIVATE vise::offline_core)
target_compile_features(vise_object_spawn_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_object_spawn_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_object_spawn_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.object_spawn COMMAND vise_object_spawn_tests)
set_tests_properties(vise.core.object_spawn PROPERTIES TIMEOUT 15)

add_executable(vise_item_give_tests
    item_give_tests.cpp
)
target_link_libraries(vise_item_give_tests PRIVATE vise::offline_core)
target_compile_features(vise_item_give_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_item_give_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_item_give_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.item_give COMMAND vise_item_give_tests)
set_tests_properties(vise.core.item_give PROPERTIES TIMEOUT 15)

add_executable(vise_bank_balance_tests bank_balance_tests.cpp)
target_link_libraries(vise_bank_balance_tests PRIVATE vise::offline_core)
if(MSVC)
    target_compile_options(vise_bank_balance_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_bank_balance_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.bank_balance COMMAND vise_bank_balance_tests)
set_tests_properties(vise.core.bank_balance PROPERTIES TIMEOUT 15)

add_executable(vise_subtitle_tests subtitle_tests.cpp)
target_link_libraries(vise_subtitle_tests PRIVATE vise::offline_core)
target_compile_features(vise_subtitle_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_subtitle_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_subtitle_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.subtitle COMMAND vise_subtitle_tests)
set_tests_properties(vise.core.subtitle PROPERTIES TIMEOUT 15)

add_executable(vise_log_writer_tests log_writer_tests.cpp)
target_link_libraries(vise_log_writer_tests PRIVATE vise::offline_core)
target_compile_features(vise_log_writer_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_log_writer_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_log_writer_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.log_writer COMMAND vise_log_writer_tests)
set_tests_properties(vise.core.log_writer PROPERTIES TIMEOUT 30)

add_executable(vise_clothing_inventory_tests
    clothing_inventory_tests.cpp
)
target_link_libraries(vise_clothing_inventory_tests PRIVATE vise::offline_core)
target_compile_features(vise_clothing_inventory_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_clothing_inventory_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_clothing_inventory_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.clothing_inventory COMMAND vise_clothing_inventory_tests)
set_tests_properties(vise.core.clothing_inventory PROPERTIES TIMEOUT 15)

add_executable(vise_overlay_boot_gate_tests
    overlay_boot_gate_tests.cpp
)
target_link_libraries(vise_overlay_boot_gate_tests PRIVATE vise::offline_core)
target_compile_features(vise_overlay_boot_gate_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_overlay_boot_gate_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_overlay_boot_gate_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.overlay_boot_gate COMMAND vise_overlay_boot_gate_tests)
set_tests_properties(vise.core.overlay_boot_gate PROPERTIES TIMEOUT 15)

add_executable(vise_frame_gen_compat_tests
    frame_gen_compat_tests.cpp
)
target_link_libraries(vise_frame_gen_compat_tests PRIVATE vise::offline_core)
target_compile_features(vise_frame_gen_compat_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_frame_gen_compat_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_frame_gen_compat_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.frame_gen_compat COMMAND vise_frame_gen_compat_tests)
set_tests_properties(vise.core.frame_gen_compat PROPERTIES TIMEOUT 15)

add_executable(vise_item_catalog_tests
    item_catalog_tests.cpp
)
target_link_libraries(vise_item_catalog_tests PRIVATE vise::offline_core)
target_compile_features(vise_item_catalog_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_item_catalog_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_item_catalog_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.item_catalog COMMAND vise_item_catalog_tests)
set_tests_properties(vise.core.item_catalog PROPERTIES TIMEOUT 15)

add_executable(vise_vehicle_mod_shop_tests
    vehicle_mod_shop_tests.cpp
)
target_link_libraries(vise_vehicle_mod_shop_tests PRIVATE vise::offline_core)
target_compile_features(vise_vehicle_mod_shop_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_vehicle_mod_shop_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_vehicle_mod_shop_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.vehicle_mod_shop COMMAND vise_vehicle_mod_shop_tests)
set_tests_properties(vise.core.vehicle_mod_shop PROPERTIES TIMEOUT 15)

if(WIN32)
    add_executable(vise_mapped_image_tests mapped_image_tests.cpp)
    target_link_libraries(vise_mapped_image_tests PRIVATE vise::offline_core)
    if(MSVC)
        target_compile_options(vise_mapped_image_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME vise.core.kelvaroq_image_hint COMMAND vise_mapped_image_tests)
endif()
add_library(vise_mod_package_fixture SHARED
    mod_package_fixture_plugin.cpp
)
target_link_libraries(vise_mod_package_fixture PRIVATE vise::sdk)
set_target_properties(vise_mod_package_fixture PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(vise_mod_package_fixture PRIVATE -Wl,--hash-style=both)
endif()
if(MSVC)
    target_compile_options(vise_mod_package_fixture PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_mod_package_fixture PRIVATE -Wall -Wextra -Wpedantic)
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/mod_package_test_config.hpp"
    CONTENT "#pragma once\nconstexpr auto module_fixture = u8R\"vise($<TARGET_FILE:vise_mod_package_fixture>)vise\";\n")

add_executable(vise_mod_package_tests
    mod_package_tests.cpp
)
target_include_directories(vise_mod_package_tests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
)
target_link_libraries(vise_mod_package_tests PRIVATE vise::offline_core)
target_compile_features(vise_mod_package_tests PRIVATE cxx_std_20)
add_dependencies(vise_mod_package_tests vise_mod_package_fixture)
if(MSVC)
    target_compile_options(vise_mod_package_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_mod_package_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.mod_package COMMAND vise_mod_package_tests)
set_tests_properties(vise.core.mod_package PROPERTIES TIMEOUT 20)
