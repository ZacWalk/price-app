cmake_minimum_required(VERSION 3.21)

project(alpha-experiments LANGUAGES C VERSION 1.1.0)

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

# dd's C settings, the same script in every repository: dd_c_target(target) on every first-party C target.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

# Keep the programs and every library they link on the same CRT: the static one in Release, the debug DLL in Debug.
# This must be set before the dependencies are added so they are built alike.
if(NOT DD_WORKSPACE_BUILD)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:DebugDLL>")
endif()

# Release and RelWithDebInfo are compiled for speed with full inlining. CMake's MSVC RelWithDebInfo downgrades
# /O2's implied /Ob2 to /Ob1, which limits inlining to functions marked inline; replace /Ob1 with /Ob2 rather than
# appending (which triggers D9025) before any library is added.
if(MSVC AND DEFINED CMAKE_C_FLAGS_RELWITHDEBINFO)
    string(REGEX REPLACE "(^| )/Ob1( |$)" "\\1/Ob2\\2" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

# Instrument the application and all dependencies before any of them are added.
option(PRICE_SANITIZE "Build with AddressSanitizer (and fatal UBSan with GCC)" OFF)
if(PRICE_SANITIZE)
    if(MSVC)
        string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG}")
        set(CMAKE_MSVC_RUNTIME_CHECKS "")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

option(PRICE_BUILD_VIEWER "Build the viewer, app, on libdesktop" ON)
option(PRICE_BUILD_ALPACA "Build the read-only Alpaca viewer" ON)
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
if(PRICE_BUILD_STORAGE_BENCH OR PRICE_BUILD_ALPACA)
    price_dependency(libcandledb)
endif()
# Files, time, threads and the HTTP transport are libdesktop's sys and web, so every build fetches libdesktop; only
# the viewer links the layers above them.
price_dependency(libdesktop)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/zlib.cmake")
unset(BUILD_TESTING)

# SHA-256 for the Binance checksums: Windows' own BCrypt (src/sha256_win.c), and OpenSSL's libcrypto elsewhere
# (src/sha256_posix.c).
if(WIN32)
    set(price_sha256 bcrypt)
else()
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    set(price_sha256 OpenSSL::Crypto)
endif()

# dd's warnings, plus floating point that is precise and never contracted, so a run reproduces; Release builds for
# AVX2 on MSVC. src/features.h is not glibc's <features.h>, so GCC searches src for quoted includes alone.
function(price_options target)
    dd_c_target(${target})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    if(MSVC)
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_compile_options(${target} PRIVATE /fp:precise $<$<CONFIG:Release>:/arch:AVX2>)
        target_link_options(${target} PRIVATE /DEBUG $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
    else()
        target_compile_options(${target} PRIVATE "-iquote${CMAKE_CURRENT_SOURCE_DIR}/src"
            -ffp-contract=off -fno-fast-math)
    endif()
endfunction()

# Everything the programs compute: bars, features, the environment, agents, metrics, runs and experiments, patterns,
# the network over libnncpu's mlp, the Binance acquisition over libfindata, and publication. The HTTP transport is
# the program's to link (src/transport.c), so a test can link one that refuses every request instead.
add_library(price_core STATIC
    src/agents.c src/bars.c src/binance.c src/common.c src/download.c src/env.c src/experiment.c src/features.c
    src/metrics.c src/model.c src/network.c src/patterns.c src/publication.c src/run.c)
if(WIN32)
    target_sources(price_core PRIVATE src/publication_win.c src/sha256_win.c)
else()
    target_sources(price_core PRIVATE src/publication_posix.c src/sha256_posix.c)
endif()
price_options(price_core)
target_compile_definitions(price_core PUBLIC
    PRICE_DEPENDENCY_MANIFEST_SHA256="${price_manifest_hash}"
    PRICE_MLP_REVISION="${price_mlp_revision}")
target_link_libraries(price_core PUBLIC mlp findata libdesktop::sys libdesktop::text PRIVATE price_zlib ${price_sha256})
if(NOT WIN32)
    target_link_libraries(price_core PUBLIC m)
endif()

add_executable(price_cli src/cli.c src/transport.c)
if(WIN32)
    # Without it a path outside the ANSI code page (C:\data\漢字) reaches the CLI as '??'.
    target_sources(price_cli PRIVATE src/cli.manifest)
endif()
target_link_libraries(price_cli PRIVATE price_core libdesktop::web)
price_options(price_cli)
set_target_properties(price_cli PROPERTIES OUTPUT_NAME cli)
set(price_programs price_cli)

if(PRICE_BUILD_VIEWER)
    libdesktop_add_app(price_app
        SOURCES     src/app.c
        ICON        src/alpaca.ico
        ICON_BITMAP src/alpaca-icon.bmp
        DESCRIPTION "price-app viewer"
        OUTPUT_NAME app
    )
    target_link_libraries(price_app PRIVATE price_core libdesktop::ui)
    price_options(price_app)
    list(APPEND price_programs price_app)
endif()

if(PRICE_BUILD_ALPACA)
    add_library(alpha_alpaca_data STATIC src/alpaca.c src/common.c)
    target_link_libraries(alpha_alpaca_data PUBLIC findata_os PRIVATE candledb candledb_os libdesktop::sys libdesktop::text)
    price_options(alpha_alpaca_data)
    libdesktop_add_app(alpha_alpaca
        SOURCES     src/alpaca_app.c
        ICON        src/alpaca.ico
        ICON_BITMAP src/alpaca-icon.bmp
        DESCRIPTION "Alpha Experiments - Alpaca"
        OUTPUT_NAME alpaca
    )
    target_link_libraries(alpha_alpaca PRIVATE alpha_alpaca_data libdesktop::ui)
    price_options(alpha_alpaca)
    list(APPEND price_programs alpha_alpaca)
endif()

# Windows binaries land in exe\, with a -d suffix for Debug. Linux ones stay in the build tree, so neither they nor
# the log each writes beside itself meet the Windows ones.
foreach(target IN LISTS price_programs)
    set_target_properties(${target} PROPERTIES DEBUG_POSTFIX -d)
    if(WIN32)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/exe"
            RUNTIME_OUTPUT_DIRECTORY_DEBUG "${PROJECT_SOURCE_DIR}/exe"
            RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/exe")
    endif()
endforeach()

if(PRICE_SANITIZE AND WIN32)
    foreach(target IN LISTS price_programs)
        set_target_properties(${target} PROPERTIES DEBUG_POSTFIX "-asan")
    endforeach()
endif()

if(PRICE_BUILD_STORAGE_BENCH)
    add_executable(storage_bench tests/storage_bench.c)
    target_link_libraries(storage_bench PRIVATE price_core candledb candledb_os)
    price_options(storage_bench)
endif()

include(CTest)
if(BUILD_TESTING)
    # The suites that compute are C on tests/dd_test.h, one program with a suite an area; those that drive the
    # programs are PowerShell 7 scripts. Every test is offline and headless: fixtures are synthetic or checked in, and
    # the viewer paints out of sight.
    find_program(PWSH_EXECUTABLE NAMES pwsh REQUIRED)
    set(price_artifacts "${PROJECT_BINARY_DIR}/test-artifacts")
    if(NOT WIN32)
        # Offscreen tests need neither a display nor a playback device. Keep any files they save private to the build.
        set(home "${CMAKE_CURRENT_BINARY_DIR}/offscreen-home")
        file(MAKE_DIRECTORY "${home}/config" "${home}/data" "${home}/cache")
        set(price_offscreen_home "XDG_CONFIG_HOME=${home}/config;XDG_DATA_HOME=${home}/data;XDG_CACHE_HOME=${home}/cache")
        set(price_offscreen_environment "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy;${price_offscreen_home}")
    endif()

    if(PRICE_BUILD_ALPACA)
        add_executable(alpha_alpaca_tests tests/alpaca_tests.c)
        price_options(alpha_alpaca_tests)
        target_link_libraries(alpha_alpaca_tests PRIVATE alpha_alpaca_data candledb_os)
        file(MAKE_DIRECTORY "${price_artifacts}/alpaca")
        add_test(NAME alpaca_data COMMAND alpha_alpaca_tests --out "${price_artifacts}/alpaca")
        add_test(NAME alpaca_offscreen COMMAND alpha_alpaca --offscreen)
        # A typo stops the viewer before it opens, not on the defaults it meant to change.
        add_test(NAME alpaca_unknown_argument COMMAND alpha_alpaca --offscreen --evn x)
        set_tests_properties(alpaca_unknown_argument PROPERTIES PASS_REGULAR_EXPRESSION "unknown argument --evn")
        set_tests_properties(alpaca_data alpaca_offscreen alpaca_unknown_argument PROPERTIES
            LABELS "price;headless;alpaca" TIMEOUT 30)
        if(NOT WIN32)
            set_tests_properties(alpaca_offscreen alpaca_unknown_argument PROPERTIES
                ENVIRONMENT "${price_offscreen_environment}")
        endif()
        libdesktop_add_agent_test(alpha_alpaca NAME alpaca_agent LABELS "price;headless;alpaca")
        if(NOT WIN32 AND TEST alpaca_agent)
            set_property(TEST alpaca_agent APPEND PROPERTY ENVIRONMENT "${price_offscreen_home}")
        endif()
    endif()

    add_executable(price_tests tests/price_tests_main.c tests/market_tests.c tests/network_tests.c
        tests/binance_tests.c tests/dd_test.h tests/pa_test.h)
    price_options(price_tests)
    target_include_directories(price_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(price_tests PRIVATE price_core price_zlib)
    foreach(suite IN ITEMS market network binance)
        add_test(NAME price-app-${suite} COMMAND price_tests
            --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/binance" --out "${price_artifacts}" "${suite}.*")
        set_tests_properties(price-app-${suite} PROPERTIES LABELS "price;headless" TIMEOUT 300)
    endforeach()

    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME dd-h COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -P ${PROJECT_SOURCE_DIR}/cmake/dd-h.cmake)
    set_tests_properties(dd-h PROPERTIES LABELS "price;headless" TIMEOUT 30)

    # dd's allocation-site test (dd's docs/build.md, "The checks"): no C source of price-app's calls the C runtime's
    # allocator, or passes it on, but for tests/dd_test.h, whose tally takes its memory from malloc in every
    # repository. A scan that finds no files still exits 0, so the output must report that it checked at least one.
    add_test(NAME alloc-sites COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} "-DDIRS=src;tests"
        "-DALLOWED=tests/dd_test.h" -P ${PROJECT_SOURCE_DIR}/cmake/alloc-sites.cmake)
    set_tests_properties(alloc-sites PROPERTIES LABELS "price;headless" TIMEOUT 30
        PASS_REGULAR_EXPRESSION "alloc-sites: [1-9][0-9]* C files checked, none allocates outside the base")

    add_test(NAME generic_predictor COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${PROJECT_SOURCE_DIR}/tests/generic.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${price_artifacts}/generic")
    set_tests_properties(generic_predictor PROPERTIES LABELS "price;headless" TIMEOUT 300)

    add_executable(publication_probe tests/publication_probe.c)
    target_link_libraries(publication_probe PRIVATE price_core)
    price_options(publication_probe)
    add_test(NAME publication_concurrency COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${PROJECT_SOURCE_DIR}/tests/publication.ps1" -Probe "$<TARGET_FILE:publication_probe>"
        -Directory "${price_artifacts}/publication")
    set_tests_properties(publication_concurrency PROPERTIES LABELS "price;headless" TIMEOUT 120)

    # The CLI with a transport that refuses every request, so a download test can never reach the network.
    add_executable(download_offline_probe src/cli.c tests/no_network_transport.c)
    target_link_libraries(download_offline_probe PRIVATE price_core)
    price_options(download_offline_probe)
    add_test(NAME acquisition COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${PROJECT_SOURCE_DIR}/tests/acquisition.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -OfflineCli "$<TARGET_FILE:download_offline_probe>"
        -Directory "${price_artifacts}/acquisition")
    add_test(NAME agents_causality COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
        "${PROJECT_SOURCE_DIR}/tests/e2e.ps1" -Cli "$<TARGET_FILE:price_cli>"
        -Directory "${price_artifacts}/agents")
    set_tests_properties(acquisition agents_causality PROPERTIES LABELS "price;headless" TIMEOUT 300)

    if(PRICE_BUILD_STORAGE_BENCH)
        add_test(NAME storage_parity COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${PROJECT_SOURCE_DIR}/tests/storage.ps1" -Bench "$<TARGET_FILE:storage_bench>"
            -Directory "${price_artifacts}/storage")
        set_tests_properties(storage_parity PROPERTIES LABELS "price;headless" TIMEOUT 120)
    endif()

    if(PRICE_BUILD_VIEWER)
        add_test(NAME viewer_offscreen COMMAND price_app --offscreen)
        set_tests_properties(viewer_offscreen PROPERTIES LABELS "price;headless" TIMEOUT 30)
        add_test(NAME viewer_inputs COMMAND "${PWSH_EXECUTABLE}" -NoProfile -File
            "${PROJECT_SOURCE_DIR}/tests/viewer.ps1" -App "$<TARGET_FILE:price_app>" -Cli "$<TARGET_FILE:price_cli>"
            -Directory "${price_artifacts}/viewer")
        set_tests_properties(viewer_inputs PROPERTIES LABELS "price;headless" TIMEOUT 120)

        # The viewer's agent session (docs/mcp.md and libdesktop's docs/mcp.md), driven as an agent drives it with its
        # window out of sight: libdesktop's smoke test, and the chart tools over a synthetic run.
        libdesktop_add_agent_test(price_app NAME viewer_agent LABELS "price;headless")
        find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME viewer_mcp
                COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/test_mcp_session.py"
                        "${libdesktop_SOURCE_DIR}/tools" "$<TARGET_FILE:price_app>" "$<TARGET_FILE:price_cli>")
            set_tests_properties(viewer_mcp PROPERTIES LABELS "price;headless" TIMEOUT 120)
        endif()

        if(NOT WIN32)
            set_tests_properties(viewer_offscreen viewer_inputs PROPERTIES ENVIRONMENT
                "${price_offscreen_environment}")
            if(TEST viewer_agent)
                set_property(TEST viewer_agent APPEND PROPERTY ENVIRONMENT "${price_offscreen_home}")
            endif()
            if(TEST viewer_mcp)
                set_tests_properties(viewer_mcp PROPERTIES ENVIRONMENT "${price_offscreen_environment}")
            endif()
        endif()
    endif()
endif()