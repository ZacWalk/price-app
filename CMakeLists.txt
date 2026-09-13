cmake_minimum_required(VERSION 3.21)

project(price-app LANGUAGES C CXX VERSION 1.0.0)

if(WIN32 AND NOT MSVC)
    message(FATAL_ERROR "price-app builds with MSVC on Windows; no other Windows toolchain is supported.")
endif()
if(NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "price-app builds on Windows and Linux.")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "price-app is 64-bit only; configure with an x64 toolchain.")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep the programs and every library they link on the same CRT, the DLL one. This must be set before the
# dependencies are added so they are built alike.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:DebugDLL>")

# Release and RelWithDebInfo are compiled for speed with full inlining. CMake's MSVC RelWithDebInfo downgrades
# /O2's implied /Ob2 to /Ob1, which limits inlining to functions marked inline; replace /Ob1 with /Ob2 rather than
# appending (which triggers D9025) for C and C++ before any library is added.
if(MSVC)
    foreach(_price_lang IN ITEMS C CXX)
        if(DEFINED CMAKE_${_price_lang}_FLAGS_RELWITHDEBINFO)
            string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2"
                CMAKE_${_price_lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${_price_lang}_FLAGS_RELWITHDEBINFO}")
        endif()
    endforeach()
endif()

# GCC's Release is CMake's -O3. Its Debug build checks what MSVC's Debug library checks - an index
# past the end - with libstdc++'s assertions, in the libraries too.
if(NOT MSVC)
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

option(PRICE_BUILD_VIEWER "Build the viewer, app, on libdesktop" ON)
option(PRICE_BUILD_STORAGE_BENCH "Build the SPQB and libcandledb storage benchmark" ON)

# The pins are in cmake/dd-dependencies.json. A sibling checkout (../libnncpu, ../libfindata, ../libcandledb,
# ../libdesktop) is built in its place when there is one, so a local edit there reaches this build at once; CI and a
# fresh clone build the pins. Run manifests record the pinned revisions, so recorded experiments are built with
# -DDD_SIBLINGS=OFF.
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include(FetchContent)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
set(price_dependencies "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")
file(READ "${price_dependencies}" price_dependency_declarations)
file(SHA256 "${price_dependencies}" price_manifest_hash)
string(JSON price_mlp_revision GET "${price_dependency_declarations}" dependencies libnncpu commit)

# The dependencies' own tests are theirs to run, not this build's; and of libnncpu, only its MLP library is built.
set(BUILD_TESTING OFF)
set(LIBNNCPU_LLM OFF)
dd_load_dependencies("${price_dependencies}")

# libfindata, libcandledb and libdesktop are added for this build alone: only what it links is built.
macro(price_dependency name)
    dd_dependency_arguments("${price_dependencies}" ${name} price_acquisition)
    FetchContent_Declare(${name} ${price_acquisition} EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(${name})
endmacro()
price_dependency(libfindata)
if(PRICE_BUILD_STORAGE_BENCH)
    price_dependency(libcandledb)
endif()
if(PRICE_BUILD_VIEWER)
    price_dependency(libdesktop)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/zlib.cmake")
unset(BUILD_TESTING)

# SHA-256 for the Binance checksums: Windows' own BCrypt, and OpenSSL's libcrypto elsewhere.
if(WIN32)
    set(price_sha256 bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    set(price_sha256 OpenSSL::Crypto)
endif()

# Warnings are /W4 with MSVC and -Wall -Wextra with GCC, and every target builds without one. Floating point is
# precise and never contracted, so a run reproduces; Release builds for AVX2 on MSVC.
function(price_options target)
    target_compile_features(${target} PRIVATE cxx_std_23)
    if(MSVC)
        target_include_directories(${target} PRIVATE src)
        target_compile_options(${target} PRIVATE /W4 /EHsc /permissive- /fp:precise $<$<CONFIG:Release>:/arch:AVX2>)
        target_link_options(${target} PRIVATE /DEBUG $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
    else()
        # src/features.h is not glibc's <features.h>, so src is searched for quoted includes alone.
        target_compile_options(${target} PRIVATE "-iquote${CMAKE_CURRENT_SOURCE_DIR}/src"
            -Wall -Wextra -ffp-contract=off -fno-fast-math)
    endif()
endfunction()

# The Binance acquisition is C11.
function(price_c_options target)
    set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(price_core STATIC src/agents.cpp src/bars.cpp src/common.cpp src/env.cpp src/experiment.cpp
    src/features.cpp src/metrics.cpp src/patterns.cpp src/run.cpp)
price_options(price_core)
target_compile_definitions(price_core PUBLIC
    PRICE_DEPENDENCY_MANIFEST_SHA256="${price_manifest_hash}"
    PRICE_MLP_REVISION="${price_mlp_revision}")
add_library(price_network STATIC src/mlp_adapter.cpp)
target_link_libraries(price_network PUBLIC mlp)
price_options(price_network)
target_link_libraries(price_core PUBLIC price_network)

add_library(binance_acquisition STATIC src/binance/fg_binance.c)
price_c_options(binance_acquisition)
target_include_directories(binance_acquisition PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/binance")
target_link_libraries(binance_acquisition PUBLIC findata PRIVATE price_zlib ${price_sha256})

add_executable(price_cli src/cli.cpp src/download.cpp src/publication.cpp)
if(WIN32)
    # Without it a path outside the ANSI code page (C:\data\漢字) reaches the CLI as '??'.
    target_sources(price_cli PRIVATE src/cli.manifest)
endif()
target_link_libraries(price_cli PRIVATE price_core binance_acquisition)
price_options(price_cli)
set_target_properties(price_cli PROPERTIES OUTPUT_NAME cli)
set(price_programs price_cli)

if(PRICE_BUILD_VIEWER)
    libdesktop_add_app(price_app
        SOURCES     src/app.cpp src/bars.cpp src/common.cpp
        ICON        src/app.ico
        DESCRIPTION "price-app viewer"
        OUTPUT_NAME app
    )
    target_link_libraries(price_app PRIVATE libdesktop::ui)
    price_options(price_app)
    list(APPEND price_programs price_app)
endif()

# Windows binaries land in exe\, with a -d suffix for Debug. Linux ones stay in the build tree, so neither they nor
# the log each writes beside itself meet the Windows ones.
foreach(target IN LISTS price_programs)
    set_target_properties(${target} PROPERTIES DEBUG_POSTFIX -d)
    if(WIN32)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/exe"
            RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/exe"
            RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/exe")
    endif()
endforeach()

if(PRICE_BUILD_STORAGE_BENCH)
    add_executable(storage_bench tests/storage_bench.cpp src/bars.cpp src/common.cpp)
    target_link_libraries(storage_bench PRIVATE candledb)
    price_options(storage_bench)
    if(WIN32)
        target_link_libraries(storage_bench PRIVATE psapi)
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    # The suites that drive the programs are PowerShell 7 scripts. Every test is offline and headless: fixtures are
    # synthetic, and the viewer paints out of sight.
    find_program(PWSH_EXECUTABLE NAMES pwsh REQUIRED)
    set(price_artifacts "${CMAKE_BINARY_DIR}/test-artifacts")

    add_executable(price_tests tests/network.cpp)
    target_link_libraries(price_tests PRIVATE price_network)
    price_options(price_tests)
    add_test(NAME network COMMAND price_tests "${price_artifacts}")
    set_tests_properties(network PROPERTIES LABELS "price;headless" TIMEOUT 120)

    add_executable(market_tests tests/market.cpp)
    target_link_libraries(market_tests PRIVATE price_core)
    price_options(market_tests)
    add_test(NAME market_contract COMMAND market_tests "${price_artifacts}/market")
    add_test(NAME generic_predictor COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/generic.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${price_artifacts}/generic")
    set_tests_properties(market_contract generic_predictor PROPERTIES LABELS "price;headless" TIMEOUT 300)

    add_executable(publication_probe tests/publication_probe.cpp src/publication.cpp)
    price_options(publication_probe)
    add_test(NAME publication_concurrency COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/publication.ps1" -Probe "$<TARGET_FILE:publication_probe>"
        -Directory "${price_artifacts}/publication")
    set_tests_properties(publication_concurrency PROPERTIES LABELS "price;headless" TIMEOUT 120)

    # The CLI with a transport that refuses every request, so a download test can never reach the network.
    add_executable(download_offline_probe src/cli.cpp src/download.cpp src/publication.cpp
        tests/no_network_transport.cpp)
    target_link_libraries(download_offline_probe PRIVATE price_core binance_acquisition)
    price_options(download_offline_probe)
    add_test(NAME acquisition COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/acquisition.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -OfflineCli "$<TARGET_FILE:download_offline_probe>"
        -Directory "${price_artifacts}/acquisition")
    add_test(NAME agents_causality COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${CMAKE_SOURCE_DIR}/tests/e2e.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${price_artifacts}/agents")
    set_tests_properties(acquisition agents_causality PROPERTIES LABELS "price;headless" TIMEOUT 300)

    add_executable(binance_tests tests/binance_tests.c)
    price_c_options(binance_tests)
    target_link_libraries(binance_tests PRIVATE binance_acquisition price_zlib)
    add_test(NAME binance COMMAND binance_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binance")
    set_tests_properties(binance PROPERTIES LABELS "price;headless" TIMEOUT 120)

    if(PRICE_BUILD_STORAGE_BENCH)
        add_test(NAME storage_parity COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${CMAKE_SOURCE_DIR}/tests/storage.ps1" -Bench "$<TARGET_FILE:storage_bench>"
            -Directory "${price_artifacts}/storage")
        set_tests_properties(storage_parity PROPERTIES LABELS "price;headless" TIMEOUT 120)
    endif()

    if(PRICE_BUILD_VIEWER)
        add_test(NAME viewer_offscreen COMMAND price_app --offscreen)
        set_tests_properties(viewer_offscreen PROPERTIES LABELS "price;headless" TIMEOUT 30)
        add_test(NAME viewer_inputs COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${CMAKE_SOURCE_DIR}/tests/viewer.ps1" -App "$<TARGET_FILE:price_app>" -Cli "$<TARGET_FILE:price_cli>"
            -Directory "${price_artifacts}/viewer")
        set_tests_properties(viewer_inputs PROPERTIES LABELS "price;headless" TIMEOUT 120)

        # The viewer's agent session (docs/mcp.md and libdesktop's docs/mcp.md), driven as an agent drives it with its
        # window out of sight: libdesktop's smoke test, and the chart tools over a synthetic run.
        libdesktop_add_agent_test(price_app NAME viewer_agent LABELS "price;headless")
        find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME viewer_mcp
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/test_mcp_session.py"
                        "${libdesktop_SOURCE_DIR}/tools" "$<TARGET_FILE:price_app>")
            set_tests_properties(viewer_mcp PROPERTIES LABELS "price;headless" TIMEOUT 120)
        endif()

        if(NOT WIN32)
            # An offscreen window still needs a video driver, and SDL's offscreen one needs no display. Folders of
            # their own keep what the runs save from the user's.
            set(home "${CMAKE_CURRENT_BINARY_DIR}/offscreen-home")
            file(MAKE_DIRECTORY "${home}/config" "${home}/data" "${home}/cache")
            set(price_offscreen_home "XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
            set_tests_properties(viewer_offscreen viewer_inputs PROPERTIES ENVIRONMENT
                "SDL_VIDEODRIVER=offscreen;${price_offscreen_home}")
            if(TEST viewer_agent)
                set_property(TEST viewer_agent APPEND PROPERTY ENVIRONMENT "${price_offscreen_home}")
            endif()
            if(TEST viewer_mcp)
                set_tests_properties(viewer_mcp PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen;${price_offscreen_home}")
            endif()
        endif()
    endif()
endif()
