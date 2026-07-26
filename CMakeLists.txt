cmake_minimum_required(VERSION 3.24)
project(price-app LANGUAGES C CXX VERSION 1.0.0)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
option(PRICE_BUILD_VIEWER "Build the Windows libdesktop viewer" ${WIN32})
option(PRICE_BUILD_STORAGE_BENCH "Build opt-in SPQB/libcandledb measurement tool" ON)
if(PRICE_BUILD_VIEWER AND NOT MSVC)
    message(FATAL_ERROR "The viewer requires Windows/MSVC. Use -DPRICE_BUILD_VIEWER=OFF for headless CLI.")
endif()
include(CTest)
set(NN_ENABLE_AVX2 OFF CACHE BOOL "DQN uses precise scalar binary32 kernels" FORCE)
include(cmake/dependencies.cmake)
price_dependency(libmlp)
price_dependency(libfindata)
if(PRICE_BUILD_STORAGE_BENCH)
    price_dependency(libcandledb)
endif()
if(PRICE_BUILD_VIEWER)
    price_dependency(libdesktop)
endif()
file(WRITE "${CMAKE_BINARY_DIR}/dependency-fingerprint.txt" "${price_fingerprint}")

function(price_options target)
    if(MSVC)
        target_include_directories(${target} PRIVATE src)
        target_compile_options(${target} PRIVATE /W3 /permissive- /fp:precise $<$<CONFIG:Release>:/arch:AVX2>)
        target_link_options(${target} PRIVATE /DEBUG $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
    else()
        # Our features.h is not glibc's <features.h>.
        target_compile_options(${target} PRIVATE "-iquote${CMAKE_CURRENT_SOURCE_DIR}/src"
            -Wall -Wextra -ffp-contract=off -fno-fast-math)
    endif()
endfunction()

add_library(price_core STATIC src/agents.cpp src/bars.cpp src/common.cpp
    src/env.cpp src/experiment.cpp src/features.cpp src/metrics.cpp
    src/patterns.cpp src/run.cpp)
price_options(price_core)
string(JSON price_libmlp_revision GET "${price_dependencies}" dependencies libmlp commit)
target_compile_definitions(price_core PUBLIC
    PRICE_DEPENDENCY_MANIFEST_SHA256="${price_manifest_hash}"
    PRICE_LIBMLP_REVISION="${price_libmlp_revision}")
add_library(price_network STATIC src/mlp_adapter.cpp)
target_link_libraries(price_network PUBLIC mlp)
price_options(price_network)
target_link_libraries(price_core PUBLIC price_network)
find_package(LibArchive REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_library(binance_acquisition STATIC src/binance/fg_binance.c)
set_target_properties(binance_acquisition PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(binance_acquisition PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/binance")
target_link_libraries(binance_acquisition PUBLIC findata PRIVATE LibArchive::LibArchive OpenSSL::Crypto)
if(MSVC)
    target_compile_options(binance_acquisition PRIVATE /W4)
    target_compile_definitions(binance_acquisition PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(binance_acquisition PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_executable(price_cli src/cli.cpp src/download.cpp src/publication.cpp)
if(WIN32)
    # Without it a path outside the ANSI code page (C:\data\漢字) reaches the CLI as '??'.
    target_sources(price_cli PRIVATE src/cli.manifest)
endif()
target_link_libraries(price_cli PRIVATE price_core binance_acquisition)
price_options(price_cli)
set_target_properties(price_cli PROPERTIES OUTPUT_NAME cli)
set(price_binaries price_cli)

if(PRICE_BUILD_VIEWER)
    platform_add_app(price_app SOURCES src/app.cpp src/bars.cpp src/common.cpp
        ICON src/app.ico DESCRIPTION "price-app viewer" OUTPUT_NAME app)
    price_options(price_app)
    list(APPEND price_binaries price_app)
endif()
foreach(target IN LISTS price_binaries)
    set_target_properties(${target} PROPERTIES DEBUG_POSTFIX -d
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/exe"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/exe")
endforeach()

if(PRICE_BUILD_STORAGE_BENCH)
    add_executable(storage_bench tests/storage_bench.cpp src/bars.cpp src/common.cpp)
    target_link_libraries(storage_bench PRIVATE candledb)
    price_options(storage_bench)
    if(WIN32)
        target_link_libraries(storage_bench PRIVATE psapi)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(download_offline_probe src/cli.cpp src/download.cpp src/publication.cpp
        tests/no_network_transport.cpp)
    target_link_libraries(download_offline_probe PRIVATE price_core binance_acquisition)
    price_options(download_offline_probe)
    add_executable(publication_probe tests/publication_probe.cpp src/publication.cpp)
    price_options(publication_probe)
    add_executable(price_tests tests/network.cpp)
    target_link_libraries(price_tests PRIVATE price_network)
    price_options(price_tests)
    add_test(NAME network COMMAND price_tests "${CMAKE_BINARY_DIR}/test-artifacts")
    set_tests_properties(network PROPERTIES LABELS price TIMEOUT 120)
    find_program(PWSH_EXECUTABLE NAMES pwsh REQUIRED)
    add_executable(market_tests tests/market.cpp)
    target_link_libraries(market_tests PRIVATE price_core)
    price_options(market_tests)
    add_test(NAME market_contract COMMAND market_tests "${CMAKE_BINARY_DIR}/test-artifacts/market")
    add_test(NAME generic_predictor COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/generic.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${CMAKE_BINARY_DIR}/test-artifacts/generic")
    set_tests_properties(market_contract generic_predictor PROPERTIES LABELS price TIMEOUT 300)
    add_test(NAME publication_concurrency COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/publication.ps1" -Probe "$<TARGET_FILE:publication_probe>"
        -Directory "${CMAKE_BINARY_DIR}/test-artifacts/publication")
    set_tests_properties(publication_concurrency PROPERTIES LABELS price TIMEOUT 120)
    add_test(NAME acquisition COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/acquisition.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -OfflineCli "$<TARGET_FILE:download_offline_probe>"
        -Directory "${CMAKE_BINARY_DIR}/test-artifacts/acquisition")
    add_test(NAME agents_causality COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/e2e.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${CMAKE_BINARY_DIR}/test-artifacts/agents")
    set_tests_properties(acquisition agents_causality PROPERTIES LABELS price TIMEOUT 300)
    add_executable(binance_tests tests/binance_tests.c)
    set_target_properties(binance_tests PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_link_libraries(binance_tests PRIVATE binance_acquisition LibArchive::LibArchive OpenSSL::Crypto)
    if(MSVC)
        target_compile_options(binance_tests PRIVATE /W4)
        target_compile_definitions(binance_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(binance_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME binance COMMAND binance_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binance")
    set_tests_properties(binance PROPERTIES LABELS price TIMEOUT 120)
    add_test(NAME dd_adoption COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File "${CMAKE_SOURCE_DIR}/tests/dd-adoption.ps1")
    set_tests_properties(dd_adoption PROPERTIES LABELS price TIMEOUT 120)
    if(PRICE_BUILD_STORAGE_BENCH)
        add_test(NAME storage_parity COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${CMAKE_SOURCE_DIR}/tests/storage.ps1" -Bench "$<TARGET_FILE:storage_bench>"
            -Directory "${CMAKE_BINARY_DIR}/test-artifacts/storage")
        set_tests_properties(storage_parity PROPERTIES LABELS price TIMEOUT 120)
    endif()
    if(PRICE_BUILD_VIEWER)
        add_test(NAME viewer_offscreen COMMAND price_app --offscreen)
        add_test(NAME viewer_inputs COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${CMAKE_SOURCE_DIR}/tests/viewer.ps1" -App "$<TARGET_FILE:price_app>" -Cli "$<TARGET_FILE:price_cli>"
            -Directory "${CMAKE_BINARY_DIR}/test-artifacts/viewer")
        set_tests_properties(viewer_offscreen PROPERTIES LABELS price TIMEOUT 30)
        set_tests_properties(viewer_inputs PROPERTIES LABELS price TIMEOUT 120)
    endif()
endif()
