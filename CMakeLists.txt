# Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
# See LICENSE for license information.
# SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

cmake_minimum_required(VERSION 3.20)
project(clang-warp LANGUAGES C CXX)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(LLVM 18.1 REQUIRED CONFIG)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
message(STATUS "LLVM ${LLVM_PACKAGE_VERSION} in ${LLVM_INSTALL_PREFIX}")

# Ubuntu names it libclang-cpp.so.18.1, without the plain .so link.
find_library(CLANG_CPP NAMES clang-cpp libclang-cpp.so.${LLVM_VERSION_MAJOR}.${LLVM_VERSION_MINOR}
  PATHS ${LLVM_LIBRARY_DIR} NO_DEFAULT_PATH REQUIRED)

add_executable(clang-warp src/clang-warp.cpp)
target_include_directories(clang-warp SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_compile_definitions(clang-warp PRIVATE CLANG_WARP_LLVM_DIR="${LLVM_INSTALL_PREFIX}")
target_compile_options(clang-warp PRIVATE -fno-rtti -fno-exceptions -Wall -Wextra -Wno-unused-parameter)
target_link_directories(clang-warp PRIVATE ${LLVM_LIBRARY_DIR})
# lld is only shipped as static libraries; clang and LLVM come from the shared ones it links against.
target_link_libraries(clang-warp PRIVATE lldELF lldCommon ${CLANG_CPP} LLVM ZLIB::ZLIB zstd Threads::Threads)

add_custom_command(TARGET clang-warp POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E create_symlink clang-warp clang-warp++
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

install(TARGETS clang-warp RUNTIME DESTINATION bin)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/clang-warp++ DESTINATION bin)
