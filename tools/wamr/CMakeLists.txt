# librae_wamr.a: WAMR's fast interpreter, and with RAE_WAMR_AOT its AOT
# loader (the code wamrc compiled ahead of time, mapped executable), no JIT, no
# libc of its own (a module's imports are host functions lib/wasm grants), and
# lib/wasm's glue. Configured by tools/wamr/build.sh.
cmake_minimum_required(VERSION 3.14)
project(rae_wamr C ASM)

set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
option(RAE_WAMR_AOT "WAMR's AOT loader (macOS, Linux)" OFF)
if(RAE_WAMR_AOT)
  set(WAMR_BUILD_AOT 1)
  # an AOT module's `rae.interface`, which lib/wasm reads through WAMR
  set(WAMR_BUILD_LOAD_CUSTOM_SECTION 1)
else()
  set(WAMR_BUILD_AOT 0)
endif()
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_FAST_JIT 0)
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_LIB_PTHREAD 0)
set(WAMR_BUILD_THREAD_MGR 1)
set(WAMR_BUILD_MULTI_MODULE 0)
set(WAMR_BUILD_SHARED_MEMORY 0)
set(WAMR_BUILD_BULK_MEMORY 1)
set(WAMR_BUILD_REF_TYPES 1)
set(WAMR_BUILD_SIMD 0)
set(WAMR_BUILD_MINI_LOADER 0)
set(WAMR_BUILD_DUMP_CALL_STACK 0)

# On iOS, software bound checks: WAMR's hardware bound check reserves 8 GB of address space for
# every module memory, and iOS refuses the reservation ("allocate linear memory failed" for any
# module). checks/wasmInstantiate instantiates and calls a module on a device
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  set(WAMR_DISABLE_HW_BOUND_CHECK 1)
endif()

include(${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)

add_library(rae_wamr STATIC ${WAMR_RUNTIME_LIB_SOURCE} ${CMAKE_CURRENT_LIST_DIR}/rae_wasm_glue.c)
target_include_directories(rae_wamr PRIVATE ${WAMR_ROOT_DIR}/core/iwasm/include ${CMAKE_CURRENT_LIST_DIR}/../../compiler/runtime)
