# Test executables: plain Windows programs, never part of the mod.
add_executable(ht_selftest selftest.cpp)
ht_configure_target(ht_selftest)
target_link_libraries(ht_selftest PRIVATE ht_core)
ht_link_statically(ht_selftest)

# ht_proxytest stands in for the game. It imports nothing from dxgi.dll itself:
# like NeedForSpeedHeat.exe it loads d3d11.dll, and dxgi.dll arrives through
# d3d11's import table. test_version.rc makes it report file version 1.0.60.7040.
add_executable(ht_proxytest proxytest.cpp test_version.rc)
ht_configure_target(ht_proxytest)
target_include_directories(ht_proxytest PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(ht_proxytest PRIVATE ht_core d3d11 dxguid)
ht_link_statically(ht_proxytest)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME binary
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/check_binary.py"
                "$<TARGET_FILE:heattimizer>")
endif()
# We cross-compile from Linux: the runtime tests run under the host's Wine.
if(CMAKE_CROSSCOMPILING)
    find_program(HT_WINE_EXECUTABLE wine)
    if(HT_WINE_EXECUTABLE)
        add_test(NAME wine
            COMMAND "${CMAKE_SOURCE_DIR}/tests/run_wine_tests.sh" "${CMAKE_BINARY_DIR}")
        set_tests_properties(wine PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
