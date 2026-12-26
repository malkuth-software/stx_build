# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
cmake_minimum_required(VERSION 3.24)
project(PortmanComponents LANGUAGES C CXX)

set(PORTMAN_TREE "" CACHE PATH "Unmoved, completed Portman LLVM build")
set(PORTMAN_SOURCE "" CACHE PATH "Portman source root containing clang and llvm")
if(NOT IS_ABSOLUTE "${PORTMAN_TREE}" OR NOT IS_ABSOLUTE "${PORTMAN_SOURCE}")
  message(FATAL_ERROR "Provide absolute Portman build and source roots")
endif()
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
  message(FATAL_ERROR "Expected the Release component configuration")
endif()

# ClangConfig imports LLVM itself. Fix both package directories before
# entering either package and then check the paths the packages supply.
set(LLVM_DIR "${PORTMAN_TREE}/lib/cmake/llvm" CACHE PATH "" FORCE)
set(Clang_DIR "${PORTMAN_TREE}/lib/cmake/clang" CACHE PATH "" FORCE)
find_package(LLVM 23.1.7 EXACT CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${LLVM_DIR}")
find_package(Clang 23.1.7 EXACT CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${Clang_DIR}")
if(NOT LLVM_DIR STREQUAL "${PORTMAN_TREE}/lib/cmake/llvm" OR
   NOT Clang_DIR STREQUAL "${PORTMAN_TREE}/lib/cmake/clang" OR
   NOT LLVM_VERSION_PATCH EQUAL 7 OR NOT LLVM_PACKAGE_VERSION STREQUAL "23.1.7")
  message(FATAL_ERROR "Mismatched Clang or LLVM package")
endif()
file(REAL_PATH "${LLVM_BINARY_DIR}" reported_root)
if(NOT reported_root STREQUAL PORTMAN_TREE OR
   NOT LLVM_BUILD_TYPE STREQUAL "Release" OR LLVM_ENABLE_ASSERTIONS OR
   LLVM_ENABLE_RTTI OR LLVM_ENABLE_EH OR LLVM_ENABLE_SHARED_LIBS OR
   LLVM_LINK_LLVM_DYLIB OR CLANG_LINK_CLANG_DYLIB OR
   NOT LLVM_ENABLE_PLUGINS OR LLVM_EXPORT_SYMBOLS_FOR_PLUGINS)
  message(FATAL_ERROR "Expected the original static Portman Release build")
endif()

function(require_headers name source_root generated_root)
  set(actual)
  foreach(path IN LISTS ${name})
    file(REAL_PATH "${path}" resolved)
    list(APPEND actual "${resolved}")
  endforeach()
  list(SORT actual)
  set(expected "${source_root}" "${generated_root}")
  list(SORT expected)
  if(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Unexpected headers from ${name}: ${actual}")
  endif()
endfunction()
require_headers(LLVM_INCLUDE_DIRS "${PORTMAN_SOURCE}/llvm/include" "${PORTMAN_TREE}/include")
require_headers(CLANG_INCLUDE_DIRS "${PORTMAN_SOURCE}/clang/include" "${PORTMAN_TREE}/tools/clang/include")

set(ports "${PORTMAN_SOURCE}/clang/tools/driver")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
separate_arguments(llvm_definitions NATIVE_COMMAND "${LLVM_DEFINITIONS}")
llvm_map_components_to_libnames(common ${LLVM_TARGETS_TO_BUILD} MC MCParser Option Support TargetParser)
llvm_map_components_to_libnames(optimizer Analysis CodeGen Core IPO AggressiveInstCombine
  InstCombine Instrumentation ObjCARCOpts ScalarOpts TransformUtils Vectorize)

function(component name)
  add_executable(${name} entry.cpp)
  target_include_directories(${name} SYSTEM PRIVATE "${ports}" ${CLANG_INCLUDE_DIRS} ${LLVM_INCLUDE_DIRS})
  target_compile_options(${name} PRIVATE ${llvm_definitions} -fno-exceptions -fno-rtti
    -fvisibility-inlines-hidden -Wall -Wextra -Werror)
  # Match the Darwin branch of LLVM's export_executable_symbols.
  set_target_properties(${name} PROPERTIES ENABLE_EXPORTS ON)
  if(APPLE)
    target_link_options(${name} PRIVATE -rdynamic)
  endif()
  set(deps clangDriver clangFrontend clangOptions clangBasic ${common} ${ARGN})
  foreach(lib IN LISTS deps)
    get_target_property(kind ${lib} TYPE)
    get_target_property(file ${lib} IMPORTED_LOCATION_RELEASE)
    if(NOT kind STREQUAL "STATIC_LIBRARY" OR NOT EXISTS "${file}")
      message(FATAL_ERROR "Missing matching static archive for ${lib}")
    endif()
    file(REAL_PATH "${file}" actual)
    if(NOT actual STREQUAL "${PORTMAN_TREE}/lib/lib${lib}.a")
      message(FATAL_ERROR "Unexpected ${lib} archive ${actual}")
    endif()
  endforeach()
  target_link_libraries(${name} PRIVATE ${deps})
endfunction()

component(clang3-cc1 clangFrontendTool clangCodeGen clangSerialization ${optimizer})
component(clang3-cc1as)
target_compile_definitions(clang3-cc1as PRIVATE PORTMAN_ASSEMBLER=1)
