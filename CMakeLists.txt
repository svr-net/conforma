cmake_minimum_required(VERSION 3.16)
project(conforma VERSION 3.7.0 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Language level: C++20 by default; -DCONFORMA_CXX_STANDARD=23 is accepted.
# ---------------------------------------------------------------------------
set(CONFORMA_CXX_STANDARD 20 CACHE STRING "C++ standard to build with (20 or 23)")
set(CMAKE_CXX_STANDARD ${CONFORMA_CXX_STANDARD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CONFORMA_SIMD "Let the compiler use AVX2 for the lanes of the math kernels (x86-64 only; the same digits)" OFF)
option(CONFORMA_WASM "Apply Emscripten/WebAssembly flags (extension seam, not verified)" OFF)
option(CONFORMA_WERROR "Treat warnings as errors" OFF)
option(CONFORMA_TESTS "Build the unit tests (test_conforma); OFF builds only the library and the command" ON)
option(CONFORMA_GPU "Build the Vulkan level of the math backend `gpu` (needs the Vulkan headers and glslangValidator; Vulkan itself is opened at run time)" OFF)

# ---------------------------------------------------------------------------
# Build types: Debug, Release (default), ASan, UBSan, ASanUBSan, TSan, Coverage.
# ---------------------------------------------------------------------------
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS Debug Release ASan UBSan ASanUBSan TSan Coverage)

set(_conforma_san_common "-O1 -g -fno-omit-frame-pointer")
set(CMAKE_CXX_FLAGS_ASAN "${_conforma_san_common} -fsanitize=address"
    CACHE STRING "Flags for AddressSanitizer builds" FORCE)
set(CMAKE_CXX_FLAGS_UBSAN "${_conforma_san_common} -fsanitize=undefined -fno-sanitize-recover=undefined"
    CACHE STRING "Flags for UndefinedBehaviorSanitizer builds" FORCE)
set(CMAKE_CXX_FLAGS_ASANUBSAN
    "${_conforma_san_common} -fsanitize=address,undefined -fno-sanitize-recover=undefined"
    CACHE STRING "Flags for combined ASan+UBSan builds" FORCE)
set(CMAKE_CXX_FLAGS_TSAN "${_conforma_san_common} -fsanitize=thread"
    CACHE STRING "Flags for ThreadSanitizer builds" FORCE)
# Coverage (the docker target `coverage`): no optimisation, so that each line is counted where
# it is written; the counters are updated atomically, because the actor runtime and the
# kernels run on several threads; the paths in the notes are absolute, for gcovr. No debug
# information: gcov does not read it, and the programs compiled against the library would be
# tens of megabytes each.
set(CMAKE_CXX_FLAGS_COVERAGE "-O0 --coverage -fprofile-update=atomic -fprofile-abs-path"
    CACHE STRING "Flags for coverage builds" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_COVERAGE "--coverage" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_ASAN "-fsanitize=address" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_UBSAN "-fsanitize=undefined" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_ASANUBSAN "-fsanitize=address,undefined" CACHE STRING "" FORCE)
set(CMAKE_EXE_LINKER_FLAGS_TSAN "-fsanitize=thread" CACHE STRING "" FORCE)
mark_as_advanced(CMAKE_CXX_FLAGS_ASAN CMAKE_CXX_FLAGS_UBSAN CMAKE_CXX_FLAGS_ASANUBSAN
                 CMAKE_CXX_FLAGS_TSAN CMAKE_CXX_FLAGS_COVERAGE CMAKE_EXE_LINKER_FLAGS_ASAN
                 CMAKE_EXE_LINKER_FLAGS_UBSAN CMAKE_EXE_LINKER_FLAGS_ASANUBSAN CMAKE_EXE_LINKER_FLAGS_TSAN
                 CMAKE_EXE_LINKER_FLAGS_COVERAGE)

find_package(Threads REQUIRED)

set(CONFORMA_SOURCES
  src/common.cpp
  src/geometry.cpp
  src/grammar.cpp
  src/links.cpp
  src/space_file.cpp
  src/math.cpp
  src/math_gpu.cpp
  src/math_qpu.cpp
  src/math_vulkan.cpp
  src/math_webgpu.cpp
  src/quantum.cpp
  src/value.cpp
  src/actor.cpp
  src/kernel.cpp
  src/lexer.cpp
  src/parser.cpp
  src/typecheck.cpp
  src/ir.cpp
  src/codegen.cpp
  src/declared.cpp
  src/wasm.cpp
  src/pack.cpp
  src/stdlib.cpp
  src/engine.cpp
  src/interop.cpp
  src/bench.cpp
  src/ecga.cpp
  src/ecga_ops.cpp
)

set(CONFORMA_TEST_SOURCES
  tests/test_conforma.cpp
  tests/test_common.cpp
  tests/test_tables.cpp
  tests/test_geometry.cpp
  tests/test_space.cpp
  tests/test_quantum.cpp
  tests/test_actor.cpp
  tests/test_language.cpp
  tests/test_engine.cpp
  tests/test_library.cpp
  tests/test_math.cpp
  tests/test_ecga_kernels.cpp
  tests/test_wasm.cpp
  tests/test_ecga.cpp
  tests/test_par.cpp
  tests/test_channels.cpp
  tests/test_spans.cpp
  tests/test_grammar.cpp
  tests/test_links.cpp
  tests/test_byte_scan.cpp
  tests/test_cov_a1.cpp
  tests/test_cov_a2.cpp
  tests/test_cov_c_front.cpp
  tests/test_cov_c_codegen.cpp
  tests/test_cov_c_native.cpp
  tests/test_cov_d_quantum.cpp
  tests/test_cov_d_geometry.cpp
  tests/test_cov_d_pack.cpp
  tests/test_cov_d_fuse.cpp
  tests/test_cov_d_math.cpp
  tests/test_cov_d_ecga.cpp
  tests/test_cov_d_space.cpp
  tests/test_cov_d_actor.cpp
  tests/test_cov_d_actor_log.cpp
  tests/test_cov_b_value.cpp
  tests/test_cov_b_interop.cpp
  tests/test_cov_b_engine.cpp
  tests/test_cov_b_native.cpp
)

function(conforma_configure target)
  target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  # Each `*`, `+` and `-` of a Float rounds on its own, as in a compiled program (see `build`
  # in src/main.cpp): no multiply-add fused by the compiler.
  target_compile_options(${target} PRIVATE -ffp-contract=off)
  # A section for each function and each table: a compiled program is linked with the runtime library, and the linker
  # leaves out of it, and out of the command, what nothing reaches.
  target_compile_options(${target} PRIVATE -ffunction-sections -fdata-sections)
  if(APPLE)
    target_link_options(${target} PRIVATE -Wl,-dead_strip)
  else()
    target_link_options(${target} PRIVATE -Wl,--gc-sections)
  endif()
  if(CONFORMA_WERROR)
    target_compile_options(${target} PRIVATE -Werror)
  endif()
  if(CONFORMA_SIMD)
    target_compile_options(${target} PRIVATE -mavx2)
    target_compile_definitions(${target} PRIVATE CONFORMA_SIMD_AVX2=1)
  endif()
  if(CONFORMA_WASM)
    if(EMSCRIPTEN)
      target_compile_options(${target} PRIVATE -pthread)
      target_link_options(${target} PRIVATE -pthread -sPROXY_TO_PTHREAD=1 -sALLOW_MEMORY_GROWTH=1)
    else()
      message(WARNING "CONFORMA_WASM=ON without the Emscripten toolchain has no effect "
                      "(configure with emcmake). This path is an unverified seam.")
    endif()
  endif()
endfunction()

add_library(conforma_lib STATIC ${CONFORMA_SOURCES})
set_target_properties(conforma_lib PROPERTIES OUTPUT_NAME conforma)
target_include_directories(conforma_lib PUBLIC include PRIVATE src)
target_link_libraries(conforma_lib PUBLIC Threads::Threads)
conforma_configure(conforma_lib)
# -O2 where CMake's Release says -O3: programs, which carry parts of this library, are an eighth smaller. The loops of the
# kernels are unrolled by hand and compiled for each width of register, so they are as fast.
target_compile_options(conforma_lib PRIVATE $<$<CONFIG:Release>:-O2>)
if(CONFORMA_GPU)
  # The compute shader of the `gpu` level, compiled to SPIR-V here and kept in the engine as an
  # array (math_gpu_spirv.h): at run time it is only loaded. Vulkan is opened with dlopen.
  find_package(Vulkan REQUIRED COMPONENTS glslangValidator)
  set(_conforma_spirv ${CMAKE_CURRENT_BINARY_DIR}/generated/math_gpu_spirv.h)
  add_custom_command(
    OUTPUT ${_conforma_spirv}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/generated
    COMMAND ${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE} -V --target-env vulkan1.0 --vn conforma_gpu_spirv
            -o ${_conforma_spirv} ${CMAKE_CURRENT_SOURCE_DIR}/src/math_gpu.comp
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/math_gpu.comp
    COMMENT "Compiling the compute shader of the gpu level to SPIR-V")
  target_sources(conforma_lib PRIVATE ${_conforma_spirv})
  target_include_directories(conforma_lib PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated ${Vulkan_INCLUDE_DIRS})
  target_compile_definitions(conforma_lib PRIVATE CONFORMA_GPU=1)
  target_link_libraries(conforma_lib PUBLIC ${CMAKE_DL_LIBS})
endif()

add_executable(conforma_cli src/main.cpp)
set_target_properties(conforma_cli PROPERTIES OUTPUT_NAME conforma)
target_include_directories(conforma_cli PRIVATE src)
target_link_libraries(conforma_cli PRIVATE conforma_lib)
conforma_configure(conforma_cli)

if(CONFORMA_TESTS)
  add_executable(test_conforma ${CONFORMA_TEST_SOURCES})
  target_include_directories(test_conforma PRIVATE src tests)
  target_link_libraries(test_conforma PRIVATE conforma_lib)
  target_compile_definitions(test_conforma PRIVATE
    CONFORMA_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/examples"
    CONFORMA_DOCS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/docs")
  conforma_configure(test_conforma)
  if(CMAKE_BUILD_TYPE STREQUAL "Coverage")
    # Every inline function of the headers, emitted whether or not anything calls it, so that
    # one nothing calls counts as not covered rather than not being seen at all.
    target_sources(test_conforma PRIVATE tests/coverage_headers.cpp)
    set_source_files_properties(tests/coverage_headers.cpp PROPERTIES COMPILE_OPTIONS -fkeep-inline-functions)
  endif()
endif()

# `conforma build` looks for the headers and the library beside the binary:
#   <prefix>/bin/conforma   <prefix>/include/conforma/*.hpp   <prefix>/lib/libconforma.a
install(TARGETS conforma_cli RUNTIME DESTINATION bin)
install(TARGETS conforma_lib ARCHIVE DESTINATION lib)
install(DIRECTORY include/conforma DESTINATION include)

if(CONFORMA_TESTS)
  enable_testing()
  add_test(NAME test_conforma COMMAND test_conforma)
endif()
