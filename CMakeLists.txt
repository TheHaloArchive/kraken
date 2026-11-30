cmake_minimum_required(VERSION 3.5)
project(kraken)

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/CMake")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/CMake")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/CMake")

file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/bin/CMake")

set(CMAKE_CXX_STANDARD 14)
if(WIN32)
   # disable on win build
   set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=native")
endif()


function(add_cxx_compiler_flags)
    set(CMAKE_REQUIRED_QUIET true)
    include(CheckCXXCompilerFlag)
    set(flags ${CMAKE_CXX_FLAGS})
    foreach(flag ${ARGV})
        string(REGEX REPLACE "[^_A-Za-z0-9]" "_" stripped_flag "${flag}")
        set(var "CXX_COMPILER_FLAG_${stripped_flag}")
        check_cxx_compiler_flag("${flag}" "${var}")
        if(${var})
            set(flags "${flags} ${flag}")
        endif()
    endforeach()
    set(CMAKE_CXX_FLAGS ${flags} PARENT_SCOPE)
endfunction()

# GCC's loop vectorizer (on at -O3) miscompiles the LZ match copies, which copy within the output buffer from a short
# distance back and rely on each step seeing the bytes the previous step wrote: on Linux some decompressed buffers came
# out with a few wrong bytes. -O2, clang, or -O3 without this pass all decompress correctly. Compilers that do not know
# the flag skip it (add_cxx_compiler_flags checks each one).
add_cxx_compiler_flags(-O3 -fno-tree-loop-vectorize -mavx -mavx2 -msse2 -march=native -fPIC -pedantic -fpermissive -pedantic-errors -Wstrict-aliasing -Wno-misleading-indentation "-ftemplate-depth=1024" -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable -Wno-missing-braces -Wno-deprecated-declarations)
add_definitions(-DSIMDE_ENABLE_NATIVE_ALIASES -DSIMDE_ENABLE_OPENMP)
include_directories(.)

set(SOURCE
        kraken.h
        kraken.cpp
        )

add_library(kraken_static STATIC ${SOURCE})

option(KRAKEN_BUILD_TESTS "Build the kraken_static regression tests" OFF)
if(KRAKEN_BUILD_TESTS)
    enable_testing()
    add_executable(kraken_decompress_test tests/decompress_test.cpp)
    target_link_libraries(kraken_decompress_test kraken_static)
    add_test(NAME decompress_test COMMAND kraken_decompress_test)
endif()
