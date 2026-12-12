# ---- build identity, baked into the binary and printed in Heattimizer.log ----
set(HT_GIT_DESC "nogit")
find_package(Git QUIET)
if(Git_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        RESULT_VARIABLE HT_GIT_RESULT
        OUTPUT_VARIABLE HT_GIT_OUTPUT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(HT_GIT_RESULT EQUAL 0 AND NOT HT_GIT_OUTPUT STREQUAL "")
        set(HT_GIT_DESC "${HT_GIT_OUTPUT}")
    endif()
endif()
configure_file(version.h.in "${CMAKE_CURRENT_BINARY_DIR}/version.h" @ONLY)
configure_file(resources/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)

# ---- shared compile settings ----
function(ht_configure_target target)
    target_compile_features(${target} PUBLIC cxx_std_17)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_definitions(${target} PUBLIC
        # Use MinGW's own printf (supports %llu, %zu) instead of msvcrt's.
        __USE_MINGW_ANSI_STDIO=1
        UNICODE _UNICODE
        WIN32_LEAN_AND_MEAN NOMINMAX
        _WIN32_WINNT=0x0A00)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wno-unknown-pragmas
        -fno-exceptions -fno-rtti -fno-ident
        -ffunction-sections -fdata-sections)
endfunction()

function(ht_link_statically target)
    # No libstdc++-6.dll / libgcc_s_seh-1.dll next to the game exe: everything
    # the binary needs is inside it (only Windows system DLLs are imported).
    target_link_options(${target} PRIVATE
        -static -static-libgcc -static-libstdc++
        -Wl,--gc-sections)
endfunction()

# ---- platform-independent pieces + Windows helpers, shared by DLL and tests ----
add_library(ht_core STATIC
    core/build_info.cpp
    core/config.cpp
    core/hooking.cpp
    core/log.cpp
    core/profiler.cpp
    core/sha256.cpp
    core/util.cpp
    patches/cutscene_decode.cpp
    patches/splitlock_scan.cpp)
ht_configure_target(ht_core)
target_include_directories(ht_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(ht_core PUBLIC
    HEATTIMIZER_MINHOOK_VERSION="${HEATTIMIZER_MINHOOK_TAG}")
target_link_libraries(ht_core PUBLIC minhook)

# ---- the product: builds as dxgi.dll ----
add_library(heattimizer SHARED
    core/app.cpp
    dllmain.cpp
    proxy/dxgi_proxy.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
ht_configure_target(heattimizer)
set_target_properties(heattimizer PROPERTIES
    OUTPUT_NAME "dxgi"
    PREFIX ""
    CXX_STANDARD 17)
target_link_libraries(heattimizer PRIVATE ht_core)
ht_link_statically(heattimizer)
