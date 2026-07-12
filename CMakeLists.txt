cmake_minimum_required(VERSION 3.24)

project(tsc_machine VERSION 0.1.0 LANGUAGES CXX)

option(TSC_BUILD_MACHINE "Build the Windows x64 machine-code backend" ON)
option(TSC_MACHINE_BUILD_EXAMPLE "Build the machine-code example" ON)
option(TSC_MACHINE_BUILD_TESTS "Build the machine-code tests" ON)
option(TSC_MACHINE_BUILD_BENCHMARKS "Build the machine-code benchmarks" OFF)
option(TSC_FRONTEND_BUILD_EXAMPLE "Build the TypeScript frontend example" ON)
option(TSC_FRONTEND_BUILD_TESTS "Build the TypeScript frontend tests" ON)
option(TSC_VM_BUILD_EXAMPLE "Build the portable TypeScript VM example" ON)
option(TSC_VM_BUILD_TESTS "Build the portable TypeScript VM tests" ON)

if(TSC_FRONTEND_BUILD_TESTS OR TSC_VM_BUILD_TESTS OR
   (TSC_BUILD_MACHINE AND TSC_MACHINE_BUILD_TESTS))
    enable_testing()
endif()

add_library(tsc_frontend STATIC
    src/frontend/binder.cpp
    src/frontend/lexer.cpp
    src/frontend/lowering.cpp
    src/frontend/parser.cpp
    src/frontend/source.cpp
    src/frontend/syntax.cpp
)
add_library(tsc::frontend ALIAS tsc_frontend)

target_compile_features(tsc_frontend PUBLIC cxx_std_20)
target_include_directories(tsc_frontend PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(MSVC)
    target_compile_options(tsc_frontend PRIVATE /W4 /permissive- /Zc:__cplusplus)
else()
    target_compile_options(tsc_frontend PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(tsc_runtime STATIC
    src/runtime/heap.cpp
    src/runtime/value.cpp
)
add_library(tsc::runtime ALIAS tsc_runtime)

target_compile_features(tsc_runtime PUBLIC cxx_std_20)
target_include_directories(tsc_runtime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

add_library(tsc_bytecode STATIC
    src/bytecode/compiler.cpp
    src/bytecode/function.cpp
    src/bytecode/verifier.cpp
)
add_library(tsc::bytecode ALIAS tsc_bytecode)

target_compile_features(tsc_bytecode PUBLIC cxx_std_20)
target_include_directories(tsc_bytecode PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(tsc_bytecode PUBLIC tsc::frontend)

add_library(tsc_vm STATIC
    src/vm/engine.cpp
    src/vm/interpreter.cpp
)
add_library(tsc::vm ALIAS tsc_vm)

target_compile_features(tsc_vm PUBLIC cxx_std_20)
target_include_directories(tsc_vm PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(tsc_vm PUBLIC tsc::frontend tsc::bytecode tsc::runtime)

foreach(target_name IN ITEMS tsc_runtime tsc_bytecode tsc_vm)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

if(TSC_VM_BUILD_EXAMPLE)
    add_executable(tsc_vm_demo examples/vm_demo.cpp)
    target_link_libraries(tsc_vm_demo PRIVATE tsc::vm)
    if(MSVC)
        target_compile_options(tsc_vm_demo PRIVATE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(tsc_vm_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(TSC_FRONTEND_BUILD_EXAMPLE)
    add_executable(tsc_frontend_demo examples/frontend_demo.cpp)
    target_link_libraries(tsc_frontend_demo PRIVATE tsc::frontend)
    if(MSVC)
        target_compile_options(tsc_frontend_demo PRIVATE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(tsc_frontend_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(TSC_BUILD_MACHINE)
    string(TOLOWER "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}" TSC_MACHINE_ARCH)
    if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
       NOT TSC_MACHINE_ARCH MATCHES "^(x64|amd64|x86_64)$")
        message(FATAL_ERROR
            "The machine-code backend supports Windows x64 only; "
            "configure with -DTSC_BUILD_MACHINE=OFF to build the portable frontend and VM")
    endif()

    add_library(tsc_machine STATIC
        src/machine.cpp
    )
    add_library(tsc::machine ALIAS tsc_machine)

    target_compile_features(tsc_machine PUBLIC cxx_std_20)
    target_include_directories(tsc_machine PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    )
    target_compile_definitions(tsc_machine PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

    if(MSVC)
        target_compile_options(tsc_machine PRIVATE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(tsc_machine PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(TSC_MACHINE_BUILD_EXAMPLE)
        add_executable(tsc_machine_demo examples/demo.cpp)
        target_link_libraries(tsc_machine_demo PRIVATE tsc::machine)
    endif()

    if(TSC_MACHINE_BUILD_TESTS)
        add_executable(tsc_machine_tests tests/machine_tests.cpp)
        target_link_libraries(tsc_machine_tests PRIVATE tsc::machine)
        add_test(NAME tsc_machine_tests COMMAND tsc_machine_tests)
    endif()

    if(TSC_MACHINE_BUILD_BENCHMARKS)
        add_executable(tsc_machine_bench benchmarks/machine_bench.cpp)
        target_link_libraries(tsc_machine_bench PRIVATE tsc::machine)
        if(MSVC)
            target_compile_options(tsc_machine_bench PRIVATE
                /O1 /Zi /W4 /permissive- /Zc:__cplusplus
            )
        endif()
    endif()
endif()

if(TSC_VM_BUILD_TESTS)
    add_executable(tsc_binder_tests tests/binder_tests.cpp)
    target_link_libraries(tsc_binder_tests PRIVATE tsc::frontend)

    add_executable(tsc_lowering_tests tests/lowering_tests.cpp)
    target_link_libraries(tsc_lowering_tests PRIVATE tsc::frontend)

    add_executable(tsc_runtime_tests tests/runtime_tests.cpp)
    target_link_libraries(tsc_runtime_tests PRIVATE tsc::runtime)

    add_executable(tsc_bytecode_compiler_tests tests/bytecode_compiler_tests.cpp)
    target_link_libraries(tsc_bytecode_compiler_tests PRIVATE tsc::bytecode)

    add_executable(tsc_bytecode_verifier_tests tests/verifier_tests.cpp)
    target_link_libraries(tsc_bytecode_verifier_tests PRIVATE tsc::bytecode)

    add_executable(tsc_interpreter_tests tests/interpreter_tests.cpp)
    target_link_libraries(tsc_interpreter_tests PRIVATE tsc::vm)

    add_executable(tsc_vm_tests tests/vm_tests.cpp)
    target_link_libraries(tsc_vm_tests PRIVATE tsc::vm)

    foreach(test_target IN ITEMS
            tsc_binder_tests
            tsc_lowering_tests
            tsc_runtime_tests
            tsc_bytecode_compiler_tests
            tsc_bytecode_verifier_tests
            tsc_interpreter_tests
            tsc_vm_tests)
        if(MSVC)
            target_compile_options(${test_target} PRIVATE /W4 /permissive- /Zc:__cplusplus)
        else()
            target_compile_options(${test_target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(NAME ${test_target} COMMAND ${test_target})
    endforeach()
endif()

if(TSC_FRONTEND_BUILD_TESTS)
    add_executable(tsc_frontend_tests tests/frontend_tests.cpp)
    target_link_libraries(tsc_frontend_tests PRIVATE tsc::frontend)
    if(MSVC)
        target_compile_options(tsc_frontend_tests PRIVATE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(tsc_frontend_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME tsc_frontend_tests COMMAND tsc_frontend_tests)
endif()
