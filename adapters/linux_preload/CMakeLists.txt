# Portable Linux adapter building blocks (built and tested on all platforms).
add_library(vise_linux_preload_portable STATIC
    proc_maps_parser.cpp
    linux_pdata_scanner.cpp
    linux_inline_hook.cpp
)
add_library(vise::linux_preload_portable ALIAS vise_linux_preload_portable)
set_target_properties(vise_linux_preload_portable PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(vise_linux_preload_portable PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(vise_linux_preload_portable PUBLIC vise::offline_core)
target_compile_features(vise_linux_preload_portable PUBLIC cxx_std_20)

if(UNIX AND NOT APPLE)
    target_compile_definitions(vise_linux_preload_portable PRIVATE _GNU_SOURCE)
endif()

if(MSVC)
    target_compile_options(vise_linux_preload_portable PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_linux_preload_portable PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Native Linux LD_PRELOAD runtime shared library (libvise_core.so).
if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)

    add_library(vise_linux_core_preload SHARED
        linux_core_preload.cpp
    )
    set_target_properties(vise_linux_core_preload PROPERTIES
        OUTPUT_NAME "vise_core"
        PREFIX "lib"
        SUFFIX ".so"
        CXX_VISIBILITY_PRESET hidden
    )
    target_compile_definitions(vise_linux_core_preload PRIVATE
        _GNU_SOURCE
        VISE_BUILDING_CORE_DLL
    )
    target_link_libraries(vise_linux_core_preload PRIVATE
        vise::linux_preload_portable
        vise::offline_core
        vise::luau_host_api
        ${CMAKE_DL_LIBS}
        Threads::Threads
    )
    target_compile_features(vise_linux_core_preload PRIVATE cxx_std_20)
    target_compile_options(vise_linux_core_preload PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Cross-platform CTest suite for /proc/self/maps parsing, PE64 .pdata scanning,
# and x64 near-RIP detour helpers (runs on both Windows and Linux).
if(VISE_BUILD_HOSTS OR BUILD_TESTING)
    enable_testing()
    add_executable(vise_linux_portability_tests
        tests/linux_portability_tests.cpp
    )
    target_link_libraries(vise_linux_portability_tests PRIVATE
        vise::linux_preload_portable
        vise::offline_core
    )
    target_compile_features(vise_linux_portability_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_linux_portability_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(vise_linux_portability_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME vise.adapter.linux_portability COMMAND vise_linux_portability_tests)
    set_tests_properties(vise.adapter.linux_portability PROPERTIES TIMEOUT 15)

    if(UNIX AND NOT APPLE)
        add_executable(vise_linux_core_boot_test
            tests/linux_core_boot_test.cpp
        )
        add_dependencies(vise_linux_core_boot_test vise_linux_core_preload)
        target_link_libraries(vise_linux_core_boot_test PRIVATE
            vise::offline_core
            ${CMAKE_DL_LIBS}
        )
        target_compile_features(vise_linux_core_boot_test PRIVATE cxx_std_20)
        target_compile_options(vise_linux_core_boot_test PRIVATE -Wall -Wextra -Wpedantic)

        add_test(NAME vise.adapter.linux_core_boot
            COMMAND vise_linux_core_boot_test "$<TARGET_FILE:vise_linux_core_preload>")
        set_tests_properties(vise.adapter.linux_core_boot PROPERTIES
            ENVIRONMENT "VISE_LINUX_DISABLE=1"
            TIMEOUT 15)

        add_executable(vise_linux_deferred_worker_test
            tests/linux_deferred_worker_test.cpp
        )
        add_dependencies(vise_linux_deferred_worker_test vise_linux_core_preload)
        target_include_directories(vise_linux_deferred_worker_test PRIVATE
            "${PROJECT_SOURCE_DIR}/core/include"
            "${PROJECT_SOURCE_DIR}/sdk/include"
        )
        target_link_libraries(vise_linux_deferred_worker_test PRIVATE
            ${CMAKE_DL_LIBS}
            Threads::Threads
        )
        target_compile_features(vise_linux_deferred_worker_test PRIVATE cxx_std_20)
        target_compile_options(vise_linux_deferred_worker_test PRIVATE -Wall -Wextra -Wpedantic)

        add_test(NAME vise.adapter.linux_deferred_worker
            COMMAND vise_linux_deferred_worker_test "$<TARGET_FILE:vise_linux_core_preload>")
        set_tests_properties(vise.adapter.linux_deferred_worker PROPERTIES TIMEOUT 30)
    endif()
endif()
