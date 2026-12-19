add_library(vise_adapter_xinput1_4 SHARED
    proxy.cpp
    xinput1_4.def
)

set_target_properties(vise_adapter_xinput1_4 PROPERTIES
    OUTPUT_NAME "xinput1_4"
    PREFIX ""
    SUFFIX ".dll"
)

target_compile_features(vise_adapter_xinput1_4 PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_adapter_xinput1_4 PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_adapter_xinput1_4 PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(WIN32 AND BUILD_TESTING)
    add_library(vise_xinput_reentrant_orig SHARED tests/reentrant_orig.cpp tests/reentrant_orig.def)
    set_target_properties(vise_xinput_reentrant_orig PROPERTIES
        OUTPUT_NAME "xinput1_4_orig"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/orig-fixture")
    add_executable(vise_xinput_reentrant_chain_tests tests/reentrant_chain_tests.cpp)
    foreach(target IN ITEMS vise_xinput_reentrant_orig vise_xinput_reentrant_chain_tests)
        target_compile_features(${target} PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
    endforeach()
    add_dependencies(vise_xinput_reentrant_chain_tests vise_xinput_reentrant_orig vise_adapter_xinput1_4)
    add_test(NAME vise.adapter.xinput_reentrant_chain COMMAND vise_xinput_reentrant_chain_tests
        "$<TARGET_FILE:vise_adapter_xinput1_4>" "$<TARGET_FILE:vise_xinput_reentrant_orig>"
        "${CMAKE_CURRENT_BINARY_DIR}/chain-fixture")
    set_tests_properties(vise.adapter.xinput_reentrant_chain PROPERTIES TIMEOUT 10)
    add_executable(vise_xinput_proxy_tests
        tests/xinput_proxy_tests.cpp
    )
    add_dependencies(vise_xinput_proxy_tests vise_adapter_xinput1_4)
    target_compile_features(vise_xinput_proxy_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_xinput_proxy_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_xinput_proxy_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_executable(vise_xinput_pad_merge_tests
        tests/pad_merge_tests.cpp
    )
    target_compile_features(vise_xinput_pad_merge_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_xinput_pad_merge_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_xinput_pad_merge_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME vise.adapter.xinput_pad_merge COMMAND vise_xinput_pad_merge_tests)
    set_tests_properties(vise.adapter.xinput_pad_merge PROPERTIES TIMEOUT 10)

    add_executable(vise_xinput_orig_chain_tests
        tests/orig_chain_tests.cpp
    )
    target_compile_features(vise_xinput_orig_chain_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_xinput_orig_chain_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_xinput_orig_chain_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME vise.adapter.xinput_orig_chain COMMAND vise_xinput_orig_chain_tests)
    set_tests_properties(vise.adapter.xinput_orig_chain PROPERTIES TIMEOUT 10)

    add_test(NAME vise.adapter.xinput_proxy
        COMMAND vise_xinput_proxy_tests "$<TARGET_FILE:vise_adapter_xinput1_4>")
    set_tests_properties(vise.adapter.xinput_proxy PROPERTIES
        ENVIRONMENT "VISE_XINPUT_NO_BOOTSTRAP=1"
        TIMEOUT 20)
endif()
