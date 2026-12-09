cmake_minimum_required(VERSION 3.20)
project(ExchangeEngine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

find_package(Boost 1.74 CONFIG REQUIRED)
find_package(Threads REQUIRED)

add_library(project_options INTERFACE)
target_link_libraries(project_options INTERFACE Boost::headers Threads::Threads)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(project_options INTERFACE -Wall -Wextra)
    if(ENABLE_SANITIZERS)
        target_compile_options(project_options INTERFACE
            -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
        target_link_options(project_options INTERFACE -fsanitize=address,undefined)
    endif()
elseif(ENABLE_SANITIZERS)
    message(FATAL_ERROR "ENABLE_SANITIZERS requires Clang or GCC")
endif()

add_executable(server server.cpp)
target_link_libraries(server PRIVATE project_options)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    foreach(name IN ITEMS matching cancel_replies)
        add_executable(test_${name} tests/test_${name}.cpp)
        target_link_libraries(test_${name} PRIVATE project_options)
        # These tests use assert; keep assertions active in Release builds too.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(test_${name} PRIVATE -UNDEBUG)
        endif()
        add_test(NAME ${name} COMMAND test_${name})
    endforeach()
    add_test(NAME end_to_end COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_server.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/end_to_end)
    add_test(NAME accept_reset COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_accept_reset.py $<TARGET_FILE:server>
        --output-dir ${CMAKE_CURRENT_BINARY_DIR}/test-results/accept_reset)
    # Every test uses the server's fixed localhost port, including the C++ fixtures.
    set_tests_properties(matching cancel_replies end_to_end accept_reset
        PROPERTIES RUN_SERIAL TRUE TIMEOUT 120)
endif()
