# Heattimizer - CMake toolchain file for cross-compiling Windows x64 binaries on
# Linux with MinGW-w64.
#
#   cmake --preset mingw-release
#
# Distro packages that provide the compilers:
#   Arch:    mingw-w64-gcc
#   Debian:  g++-mingw-w64-x86-64
#   Fedora:  mingw64-gcc-c++

set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(HT_MINGW_PREFIX "x86_64-w64-mingw32" CACHE STRING "MinGW-w64 toolchain prefix")

set(CMAKE_C_COMPILER "${HT_MINGW_PREFIX}-gcc")
set(CMAKE_CXX_COMPILER "${HT_MINGW_PREFIX}-g++")
set(CMAKE_RC_COMPILER "${HT_MINGW_PREFIX}-windres")

# Binutils that understand PE objects.
find_program(CMAKE_AR NAMES "${HT_MINGW_PREFIX}-gcc-ar" "${HT_MINGW_PREFIX}-ar" REQUIRED)
find_program(CMAKE_RANLIB NAMES "${HT_MINGW_PREFIX}-gcc-ranlib" "${HT_MINGW_PREFIX}-ranlib" REQUIRED)
find_program(CMAKE_STRIP NAMES "${HT_MINGW_PREFIX}-strip" REQUIRED)

# Search for headers and libraries only inside the MinGW sysroot, never the
# host's. Programs (git, python, ...) still come from the host.
set(CMAKE_FIND_ROOT_PATH "/usr/${HT_MINGW_PREFIX}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
