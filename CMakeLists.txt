cmake_minimum_required(VERSION 3.21)

project(Heattimizer
    VERSION 0.2.1
    DESCRIPTION "Heattimizer - dxgi.dll proxy for Need for Speed Heat"
    LANGUAGES C CXX RC)

# Heattimizer is developed and tested on Linux only: Windows x64 binaries built
# with MinGW-w64, run under Proton (or plain Wine). Refuse anything else early.
if(NOT WIN32)
    message(FATAL_ERROR
        "Heattimizer must be configured with the MinGW-w64 toolchain:\n"
        "  cmake --preset mingw-release")
endif()
if(NOT CMAKE_SIZEOF_VOID_P STREQUAL "8")
    message(FATAL_ERROR "Heattimizer is x64 only.")
endif()
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$")
    message(FATAL_ERROR
        "Heattimizer's export thunks use GCC-style inline assembly; "
        "build with MinGW-w64 GCC (or Clang), not ${CMAKE_CXX_COMPILER_ID}.")
endif()

option(HEATTIMIZER_BUILD_TESTS
    "Build the test executables (tests/run_wine_tests.sh runs them under Wine)" ON)
option(HEATTIMIZER_FETCH_MINHOOK
    "Download MinHook from GitHub when HEATTIMIZER_MINHOOK_SOURCE_DIR is unset" ON)
set(HEATTIMIZER_MINHOOK_SOURCE_DIR "" CACHE PATH
    "Existing MinHook checkout to build instead of downloading one")
set(HEATTIMIZER_MINHOOK_REPOSITORY "https://github.com/TsudaKageyu/minhook.git"
    CACHE STRING "MinHook git repository")
set(HEATTIMIZER_MINHOOK_TAG "v1.3.4" CACHE STRING "MinHook release tag")
set(HEATTIMIZER_MINHOOK_COMMIT "c3fcafdc10146beb5919319d0683e44e3c30d537"
    CACHE STRING "MinHook commit to build (pinned for reproducibility)")

# ---------------------------------------------------------------------------
# MinHook (BSD-2-Clause, see THIRD_PARTY_NOTICES.md) - the detour library,
# proven on this game by nfsheatvr.
#
# It is four C files. MinHook's own CMakeLists is deliberately not used: the
# library is declared here as a static target so that it can never become a
# shared dependency of the game folder, carries no install rules into our
# build, and needs no policy workarounds for its old cmake_minimum_required.
# ---------------------------------------------------------------------------
if(HEATTIMIZER_MINHOOK_SOURCE_DIR)
    set(HT_MINHOOK_DIR "${HEATTIMIZER_MINHOOK_SOURCE_DIR}")
elseif(HEATTIMIZER_FETCH_MINHOOK)
    include(FetchContent)
    FetchContent_Declare(minhook
        GIT_REPOSITORY "${HEATTIMIZER_MINHOOK_REPOSITORY}"
        GIT_TAG "${HEATTIMIZER_MINHOOK_COMMIT}"
        # No such directory: FetchContent then only downloads the sources.
        SOURCE_SUBDIR "heattimizer-does-not-use-the-upstream-build")
    FetchContent_MakeAvailable(minhook)
    set(HT_MINHOOK_DIR "${minhook_SOURCE_DIR}")
else()
    message(FATAL_ERROR
        "MinHook is required. Set -DHEATTIMIZER_MINHOOK_SOURCE_DIR=/path/to/minhook "
        "or enable HEATTIMIZER_FETCH_MINHOOK.")
endif()

add_library(minhook STATIC
    "${HT_MINHOOK_DIR}/src/buffer.c"
    "${HT_MINHOOK_DIR}/src/hook.c"
    "${HT_MINHOOK_DIR}/src/trampoline.c"
    "${HT_MINHOOK_DIR}/src/hde/hde64.c")
target_include_directories(minhook PUBLIC "${HT_MINHOOK_DIR}/include")
target_include_directories(minhook PRIVATE
    "${HT_MINHOOK_DIR}/src" "${HT_MINHOOK_DIR}/src/hde")

add_subdirectory(src)
if(HEATTIMIZER_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# Everything that gets copied into the game folder, in one place:
#   build/<preset>/dist/dxgi.dll + Heattimizer.ini
add_custom_target(dist ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/dist"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:heattimizer>" "${CMAKE_BINARY_DIR}/dist/dxgi.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_SOURCE_DIR}/config/Heattimizer.ini" "${CMAKE_BINARY_DIR}/dist/Heattimizer.ini"
    DEPENDS heattimizer
    COMMENT "Collecting dxgi.dll + Heattimizer.ini into ${CMAKE_BINARY_DIR}/dist"
    VERBATIM)
