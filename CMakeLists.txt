cmake_minimum_required(VERSION 3.21)
project(ExchangeEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENABLE_SANITIZERS "Enable supported sanitizers (MSVC: ASan; GCC/Clang: ASan + UBSan)" OFF)

find_package(Boost 1.74 CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_library(project_options INTERFACE)
target_link_libraries(project_options INTERFACE Boost::headers Threads::Threads)
if(WIN32)
    target_compile_definitions(project_options INTERFACE
        WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(project_options INTERFACE ws2_32 mswsock)
endif()

if(MSVC)
    target_compile_options(project_options INTERFACE /W4 /permissive- /Zc:__cplusplus /utf-8)
    if(ENABLE_SANITIZERS)
        message(STATUS "Sanitizers: AddressSanitizer (MSVC does not provide UBSan)")
        # MSVC's default Debug runtime checks and Edit-and-Continue conflict with ASan.
        foreach(flags CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE
                      CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
            string(REGEX REPLACE "[/-]RTC[^ ]*" "" ${flags} "${${flags}}")
            string(REPLACE "/ZI" "/Zi" ${flags} "${${flags}}")
        endforeach()
        target_compile_options(project_options INTERFACE /fsanitize=address /Zi)
        target_link_options(project_options INTERFACE /INCREMENTAL:NO /DEBUG)
        get_filename_component(msvc_compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
        find_file(MSVC_ASAN_RUNTIME clang_rt.asan_dynamic-x86_64.dll
            PATHS "${msvc_compiler_directory}" NO_DEFAULT_PATH)
        if(NOT MSVC_ASAN_RUNTIME)
            message(FATAL_ERROR "MSVC ASan runtime is missing. Install the C++ AddressSanitizer component, or rerun project.py setup --sanitize.")
        endif()
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(project_options INTERFACE -Wall -Wextra)
    if(ENABLE_SANITIZERS)
        message(STATUS "Sanitizers: AddressSanitizer + UndefinedBehaviorSanitizer")
        target_compile_options(project_options INTERFACE
            -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_link_options(project_options INTERFACE -fsanitize=address,undefined)
    endif()
elseif(ENABLE_SANITIZERS)
    message(FATAL_ERROR "ENABLE_SANITIZERS requires MSVC, Clang or GCC")
endif()

add_executable(server server.cpp)
target_link_libraries(server PRIVATE project_options)

# Put ASan's DLL next to each executable so run/test need no special terminal or PATH.
function(copy_windows_asan_runtime target)
    if(MSVC AND ENABLE_SANITIZERS)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${MSVC_ASAN_RUNTIME}" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()
copy_windows_asan_runtime(server)

add_executable(trade_receiver examples/trade_receiver.cpp)
target_link_libraries(trade_receiver PRIVATE project_options)
copy_windows_asan_runtime(trade_receiver)

add_library(exchange_client INTERFACE)
target_link_libraries(exchange_client INTERFACE project_options)
target_include_directories(exchange_client INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/client)
add_executable(terminal client/terminal.cpp)
target_link_libraries(terminal PRIVATE exchange_client)
copy_windows_asan_runtime(terminal)
add_executable(buy_cancel_bot examples/buy_cancel_bot.cpp)
target_link_libraries(buy_cancel_bot PRIVATE exchange_client)
copy_windows_asan_runtime(buy_cancel_bot)

add_executable(handler_latency benchmarks/handler_latency.cpp)
target_link_libraries(handler_latency PRIVATE project_options)
if(ENABLE_SANITIZERS)
    target_compile_definitions(handler_latency PRIVATE HANDLER_BENCHMARK_SANITIZED)
endif()
copy_windows_asan_runtime(handler_latency)

# Standalone socket-learning examples, independent of the exchange protocol.
foreach(side IN ITEMS server client)
    add_executable(socket_demo_${side} examples/socket_demo/${side}.cpp)
    target_link_libraries(socket_demo_${side} PRIVATE project_options)
    copy_windows_asan_runtime(socket_demo_${side})
endforeach()
foreach(side IN ITEMS server client)
    add_executable(socket_demo_async_${side} examples/socket_demo/async_${side}.cpp)
    target_link_libraries(socket_demo_async_${side} PRIVATE project_options)
    copy_windows_asan_runtime(socket_demo_async_${side})
endforeach()

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_executable(test_client_core tests/test_client_core.cpp)
    target_link_libraries(test_client_core PRIVATE project_options)
    copy_windows_asan_runtime(test_client_core)
    add_test(NAME client_core COMMAND test_client_core)
    set_tests_properties(client_core PROPERTIES RUN_SERIAL TRUE TIMEOUT 30)
    add_test(NAME handler_benchmark_verify COMMAND handler_latency --verify)
    set_tests_properties(handler_benchmark_verify PROPERTIES RUN_SERIAL TRUE TIMEOUT 60)

    foreach(name IN ITEMS matching cancel_replies announce)
        add_executable(test_${name} tests/test_${name}.cpp)
        target_link_libraries(test_${name} PRIVATE project_options)
        copy_windows_asan_runtime(test_${name})
        add_test(NAME ${name} COMMAND test_${name})
    endforeach()
    add_test(NAME end_to_end COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_server.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/end_to_end)
    add_test(NAME accept_reset COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_accept_reset.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/accept_reset)
    add_test(NAME client COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_client.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/client)
    # Every test uses the server's fixed localhost port, including the C++ fixtures.
    set_tests_properties(matching cancel_replies announce end_to_end accept_reset client
        PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
    if(WIN32)
        # Starting fresh server processes and reconnecting is slower on Windows.
        set_tests_properties(end_to_end PROPERTIES TIMEOUT 300)
    endif()
endif()
