cmake_minimum_required(VERSION 3.21)
project(ExchangeEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# One project configuration, including tests and benchmarks.
set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration" FORCE)
if(CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_CONFIGURATION_TYPES Release CACHE STRING "Build configurations" FORCE)
endif()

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
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(project_options INTERFACE -Wall -Wextra)
endif()

add_executable(server server.cpp)
target_link_libraries(server PRIVATE project_options)

add_library(exchange_client INTERFACE)
target_link_libraries(exchange_client INTERFACE project_options)
target_include_directories(exchange_client INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/client)
add_executable(terminal client/terminal.cpp)
target_link_libraries(terminal PRIVATE exchange_client)

foreach(benchmark IN ITEMS handler_latency roundtrip_latency load_latency)
    add_executable(${benchmark} benchmarks/${benchmark}.cpp)
    target_link_libraries(${benchmark} PRIVATE project_options)
endforeach()

find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
set(BENCHMARK_SERVER "${CMAKE_CURRENT_BINARY_DIR}/benchmark_server.inc")
add_custom_command(OUTPUT "${BENCHMARK_SERVER}"
    COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/make_benchmark_server.py
        ${CMAKE_CURRENT_SOURCE_DIR}/server.cpp "${BENCHMARK_SERVER}"
    DEPENDS server.cpp benchmarks/make_benchmark_server.py
    VERBATIM)
add_executable(server_latency benchmarks/server_latency.cpp "${BENCHMARK_SERVER}")
target_include_directories(server_latency PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(server_latency PRIVATE project_options)

include(CTest)
if(BUILD_TESTING)
    add_executable(test_client_core tests/test_client_core.cpp)
    target_link_libraries(test_client_core PRIVATE project_options)

    add_test(NAME client_core COMMAND test_client_core)
    set_tests_properties(client_core PROPERTIES RUN_SERIAL TRUE TIMEOUT 30)
    add_test(NAME handler_benchmark_verify COMMAND handler_latency --verify)
    set_tests_properties(handler_benchmark_verify PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)

    add_test(NAME roundtrip_benchmark_verify COMMAND ${Python3_EXECUTABLE} -B
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/run_roundtrip.py
        --server $<TARGET_FILE:server> --client $<TARGET_FILE:roundtrip_latency> --verify)
    set_tests_properties(roundtrip_benchmark_verify PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)

    add_test(NAME load_benchmark_verify COMMAND ${Python3_EXECUTABLE} -B
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/run_load.py
        --server $<TARGET_FILE:server> --client $<TARGET_FILE:load_latency> --verify)
    set_tests_properties(load_benchmark_verify PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)

    add_test(NAME server_benchmark_verify COMMAND server_latency --verify)
    set_tests_properties(server_benchmark_verify PROPERTIES RUN_SERIAL TRUE TIMEOUT 180)

    foreach(name IN ITEMS matching cancel_replies announce)
        add_executable(test_${name} tests/test_${name}.cpp)
        target_link_libraries(test_${name} PRIVATE project_options)
        add_test(NAME ${name} COMMAND test_${name})
    endforeach()
    add_test(NAME end_to_end COMMAND ${Python3_EXECUTABLE} -B
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_server.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/end_to_end)
    add_test(NAME accept_reset COMMAND ${Python3_EXECUTABLE} -B
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_accept_reset.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/accept_reset)
    add_test(NAME client COMMAND ${Python3_EXECUTABLE} -B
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
