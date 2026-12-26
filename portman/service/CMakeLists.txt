# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
cmake_minimum_required(VERSION 3.24)
project(PortmanService LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(PORTMAN_STXLIB_ROOT "" CACHE PATH "Private STXlib source root from forge prepare --service")
set(transport "${PORTMAN_STXLIB_ROOT}/src/hosted/portman")
if(NOT IS_ABSOLUTE "${PORTMAN_STXLIB_ROOT}" OR NOT EXISTS "${transport}/transport.cpp")
    message(FATAL_ERROR "Pass the prepared Portman service fork as PORTMAN_STXLIB_ROOT")
endif()
file(STRINGS "${PORTMAN_STXLIB_ROOT}/include/stxlib/children.hpp" capture REGEX "capture_apart")
if(NOT capture)
    message(FATAL_ERROR "Expected the STXlib child-process fork from forge prepare --service")
endif()

# The controller and each test own one static state. Keep this build
# separate from LLVM so its dialect and runtime policy remain private.
set(STXLIB_STATE_SHARED OFF CACHE BOOL "Use a single static state per executable")
set(STXLIB_TESTS OFF CACHE BOOL "Run STXlib's own suites in a separate build")
set(STXLIB_MANAGED_SAFEPOINTS OFF CACHE BOOL "No pass plugin in the service build")
if(STXLIB_STATE_SHARED OR STXLIB_MANAGED_SAFEPOINTS)
    message(FATAL_ERROR "The service requires static state and no managed plugin")
endif()
add_subdirectory("${PORTMAN_STXLIB_ROOT}" stxlib EXCLUDE_FROM_ALL)
target_sources(stxlib_boundary PRIVATE "${transport}/transport.cpp")

add_library(portman_jobs STATIC protocol.cpp execution.cpp)
# Search runs in STXlib's headers. Only the boundary and its transitive
# state have out-of-line operations in this component.
target_link_libraries(portman_jobs PUBLIC stxlib::boundary)
target_include_directories(portman_jobs PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(portman_jobs PUBLIC
    -fno-rtti -fno-exceptions -fno-fast-math -ffp-contract=off -fno-math-errno
    -Wall -Wextra -Wpedantic -Wconversion -Wshadow)

add_executable(clang3-service main.cpp session.cpp)
target_link_libraries(clang3-service PRIVATE portman_jobs)
target_include_directories(clang3-service PRIVATE "${transport}")
install(TARGETS clang3-service RUNTIME DESTINATION bin)
install(FILES "${PORTMAN_STXLIB_ROOT}/LICENSE" DESTINATION share/clang3 RENAME STXlib-LICENSE.txt)
install(FILES "../../LICENSE" DESTINATION share/clang3)

include(CTest)
if(BUILD_TESTING)
    foreach(piece IN ITEMS protocol execution)
        add_executable(portman_${piece}_tests "../tests/${piece}.cpp")
        target_link_libraries(portman_${piece}_tests PRIVATE portman_jobs)
        add_test(NAME portman_${piece} COMMAND portman_${piece}_tests)
        set_tests_properties(portman_${piece} PROPERTIES TIMEOUT 60)
    endforeach()
endif()
