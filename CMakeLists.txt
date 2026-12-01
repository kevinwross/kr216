cmake_minimum_required(VERSION 3.25)
project(kr216 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /WX /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()

# The host text display is the shared krc::display package, installed by KRCompiler; this
# repository does not carry a copy of it (docs/display-abi.md). A configure without the
# package fails here rather than at link time.
#
# The emulator's window and headless presentation come from krc::presenter, a sibling of
# krc-display (ADR 0074). It is a front-end dependency: the emulator tool links it, the
# machine core does not. The surface default presents the platform window, so an automated
# caller that must not open one passes --display=null explicitly (the null backend is always
# compiled), and --screenshot without --display is the other headless form. A source build with
# -DKR216_DISPLAY=OFF links no presenter at all and is the headless path for a host that cannot
# provision the Linux package's required SDL2; its callers pass --display=null as well.
option(KR216_DISPLAY "Build the emulator's presenter-backed display window (krc-presenter)" ON)
if(KR216_DISPLAY)
    # krc-display and krc-presenter are two package configs over one install's export set:
    # `krc-targets.cmake` defines krc::toolchain, krc::debug, krc::display, krc::vmcli and
    # krc::presenter together, and refuses a partial set. A cached krc-display_DIR from a
    # configure made before the presenter existed names a prefix that carries the older
    # three-target set, so the second find would trip that guard. Resolve the presenter from
    # the search path first, then pin krc-display to the same install it came from.
    find_package(krc-presenter CONFIG QUIET)
    if(krc-presenter_FOUND)
        get_filename_component(_krc_presenter_prefix "${krc-presenter_DIR}/../../.." ABSOLUTE)
        if(EXISTS "${_krc_presenter_prefix}/lib/cmake/krc-display/krc-display-config.cmake")
            set(krc-display_DIR "${_krc_presenter_prefix}/lib/cmake/krc-display"
                CACHE PATH "Directory containing krc-display-config.cmake" FORCE)
        endif()
    endif()
    find_package(krc-presenter CONFIG REQUIRED)
else()
    message(STATUS "display support is off: the emulator builds without krc-presenter")
endif()
find_package(krc-display CONFIG REQUIRED)

# krc::vmcli is the header-only `krvm surface 1` model and parser (ADR 0074,
# docs/vm-cli.md); the emulator's CLI and its tests consume the same tables the
# schema and the generated help are built from. It lives in the same install as
# krc::display and krc::presenter: all five package configs load one
# `krc-targets.cmake` export set, and including it a second time from another
# prefix fails the configure. Pin the package to the install krc-display resolved
# from, so the export set is loaded once, from one prefix.
if(krc-display_DIR)
    get_filename_component(_krc_display_prefix "${krc-display_DIR}/../../.." ABSOLUTE)
    if(EXISTS "${_krc_display_prefix}/lib/cmake/krc-vmcli/krc-vmcli-config.cmake")
        set(krc-vmcli_DIR "${_krc_display_prefix}/lib/cmake/krc-vmcli"
            CACHE PATH "Directory containing krc-vmcli-config.cmake" FORCE)
    endif()
    unset(_krc_display_prefix)
endif()
find_package(krc-vmcli CONFIG REQUIRED)

# The `--dump-schema` document and its JSON schema are the family's, not this
# repository's: the golden and the schema live in the compiler checkout, like the
# guest runtime and the packages. Both defaults point there so a sibling checkout
# needs no extra configuration.
set(KR216_VMCLI_GOLDEN
    "${CMAKE_CURRENT_SOURCE_DIR}/../krcompiler/tests/fixtures/vmcli/surface1.json"
    CACHE FILEPATH "The byte golden every VM's --dump-schema prints")
set(KR216_VMCLI_SCHEMA
    "${CMAKE_CURRENT_SOURCE_DIR}/../krcompiler/docs/vm-cli.schema.json"
    CACHE FILEPATH "The JSON schema the --dump-schema document satisfies")
# The schema validator is a Node script, like kr232's: the row exists only where a
# validator can run, so a host without Node shows the skip in its row count
# instead of passing silently.
find_program(KR216_NODE_EXECUTABLE NAMES node)

# src/ is host code, built by the host toolchain. src216/ is guest code, compiled by
# `krc --target=kr216`, and is deliberately not part of this build: the boundary is which
# compiler builds the tree (AGENTS.local.md, architecture boundaries).
set(SOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckBoundary.cmake")
unset(SOURCE_ROOT)

# The guest tests need krc and krld. Asking for them is explicit, because a
# configure that finds nothing used to register no rows and still report success:
# with the option ON the toolchain is required and its absence stops the
# configure, and with it OFF no row is registered and the configure says so.
option(KR216_BUILD_GUEST_TESTS "Build the guest program tests, which need krc and krld" OFF)
set(KRC_EXECUTABLE "" CACHE FILEPATH "krc executable used by guest program tests (legacy alias)")
set(KRLD_EXECUTABLE "" CACHE FILEPATH "krld executable used by guest program tests (legacy alias)")
set(KRG_KRC "" CACHE FILEPATH "krc executable used by guest program tests")
set(KRG_KRLD "" CACHE FILEPATH "krld executable used by guest program tests")
set(KRG_LEGACY_KRC "${KRC_EXECUTABLE}")
set(KRG_LEGACY_KRLD "${KRLD_EXECUTABLE}")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/KrGuest.cmake")
if(KR216_BUILD_GUEST_TESTS)
    krguest_find_toolchain()
else()
    message(STATUS "guest program tests are off: pass -DKR216_BUILD_GUEST_TESTS=ON to run them")
endif()

add_subdirectory(src)
add_subdirectory(tools)
add_subdirectory(tests)

# Guest code (src216/) is compiled by `krc --target=kr216`, never by this build. The target
# exists so the gap is explicit rather than silent: it names what is missing and fails,
# until the compiler has a kr216 backend (kr216-plan.md M2).
add_custom_target(guest
    COMMAND ${CMAKE_COMMAND} -E echo "guest: src216/ needs krc with --target=kr216, which this toolchain does not have yet (kr216-plan.md M2)"
    COMMAND ${CMAKE_COMMAND} -E false
    VERBATIM)

# Re-run the boundary check as a test too, so a cross-tree include fails even when a
# build directory was configured before the include was added.
add_test(NAME boundary
         COMMAND ${CMAKE_COMMAND} -DSOURCE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckBoundary.cmake)
