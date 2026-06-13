# lob-matching-engine -- zero-dependency C++20 limit order book + matching engine.
#
# The whole engine is header-only (include/, baseline/, backtest/); the .cpp
# files are tools and tests. No third-party code anywhere: tests use the
# ~40-line harness in tests/test.hpp, benchmarks use the in-tree rdtsc clock.
cmake_minimum_required(VERSION 3.20)
project(lob_matching_engine CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LOB_WERROR "Treat warnings as errors" ON)
# -march=native (or /arch:AVX2) is for BENCHMARKING ONLY: it pins the binary to
# the build machine's ISA. Distributable builds should configure -DLOB_NATIVE=OFF.
option(LOB_NATIVE "Tune Release builds for the build machine (benchmarking only)" ON)
set(LOB_SANITIZE "" CACHE STRING "Sanitizers: 'address;undefined' or 'thread' (GCC/Clang), 'address' (MSVC)")
option(LOB_FUZZ "Build fuzz_itch with -fsanitize=fuzzer (Clang only)" OFF)

# ---- shared interface: headers + warnings + tuning -------------------------
add_library(lob INTERFACE)
# Root on the include path so engine headers are <lob/...> and the baseline /
# backtester are "baseline/..." / "backtest/...".
target_include_directories(lob INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR})

function(lob_configure tgt)
    target_link_libraries(${tgt} PRIVATE lob)
    if(MSVC)
        target_compile_options(${tgt} PRIVATE /W4 /permissive- /EHsc)
        if(LOB_WERROR)
            target_compile_options(${tgt} PRIVATE /WX)
        endif()
        if(LOB_NATIVE)
            target_compile_options(${tgt} PRIVATE $<$<CONFIG:Release>:/arch:AVX2>)
        endif()
    else()
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wpedantic)
        if(LOB_WERROR)
            target_compile_options(${tgt} PRIVATE -Werror)
        endif()
        target_compile_options(${tgt} PRIVATE $<$<CONFIG:Release>:-O3>)
        if(LOB_NATIVE)
            target_compile_options(${tgt} PRIVATE $<$<CONFIG:Release>:-march=native>)
        endif()
    endif()
    if(LOB_SANITIZE)
        string(REPLACE ";" "," _san "${LOB_SANITIZE}")
        if(MSVC)
            target_compile_options(${tgt} PRIVATE /fsanitize=${_san})
        else()
            target_compile_options(${tgt} PRIVATE -fsanitize=${_san} -fno-omit-frame-pointer -g)
            target_link_options(${tgt} PRIVATE -fsanitize=${_san})
        endif()
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(${tgt} PRIVATE Threads::Threads)
endfunction()

# ---- tools ------------------------------------------------------------------
foreach(tool replay_itch bench_book bench_baseline)
    add_executable(${tool} src/${tool}.cpp)
    lob_configure(${tool})
endforeach()
add_executable(run_backtest backtest/run_backtest.cpp)
lob_configure(run_backtest)

# ---- tests ------------------------------------------------------------------
enable_testing()
foreach(t test_book_invariants test_matching_semantics test_itch_parser
          test_determinism test_mpmc test_sobol test_backtest)
    add_executable(${t} tests/${t}.cpp)
    lob_configure(${t})
    add_test(NAME ${t} COMMAND ${t})
endforeach()

# fuzz_itch: a real libFuzzer target under Clang with -DLOB_FUZZ=ON; everywhere
# else it self-drives a fixed corpus of 10k random mutations (still a test).
add_executable(fuzz_itch tests/fuzz_itch.cpp)
lob_configure(fuzz_itch)
if(LOB_FUZZ AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_definitions(fuzz_itch PRIVATE LOB_LIBFUZZER=1)
    target_compile_options(fuzz_itch PRIVATE -fsanitize=fuzzer)
    target_link_options(fuzz_itch PRIVATE -fsanitize=fuzzer)
else()
    add_test(NAME fuzz_itch COMMAND fuzz_itch)
endif()
