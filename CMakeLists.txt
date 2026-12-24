cmake_minimum_required(VERSION 3.20)
project(ThePIT LANGUAGES C)

include(CheckSymbolExists)
include(CheckIncludeFile)
include(CTest)
include(FetchContent)

function(pit_add_opendoors)
    set(opendoors_subdir .)
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        set(opendoors_subdir dos)
    else()
        set(BUILD_TESTING OFF)
        set(OPENDOORS_BUILD_EXAMPLES OFF)
        set(OPENDOORS_BUILD_SHARED OFF)
        set(OPENDOORS_BUILD_STATIC ON)
        option(OPENDOORS_BUILD_LOCAL_DISPLAY "Build the OpenDoors local display" ${UNIX})
        if(OPENDOORS_BUILD_LOCAL_DISPLAY AND UNIX AND NOT APPLE)
            if(NOT ST_CONSOLE_X11 STREQUAL "OFF")
                find_path(pit_x11_headers X11/Xlib.h NO_CACHE)
            endif()
            if(NOT ST_CONSOLE_WAYLAND STREQUAL "OFF")
                find_path(pit_wayland_headers wayland-client.h NO_CACHE)
            endif()
        endif()
        if(WIN32 OR APPLE OR pit_x11_headers OR pit_wayland_headers)
            set(ST_CONSOLE_SDL OFF)
        endif()
    endif()

    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    FetchContent_Declare(OpenDoors
        URL https://github.com/RealDeuce/OpenDoors/releases/download/v6.4.0/OpenDoors-6.4.0-src.tar.gz
        URL_HASH SHA256=0706e88610ff6b1f243cdaf32127edebd54b15e2c4f64ca124b1f8d59c541b24
        SOURCE_SUBDIR "${opendoors_subdir}")
    FetchContent_MakeAvailable(OpenDoors)

    # Build the OpenDoors targets PIT uses and leave dependency install rules out.
    set_property(DIRECTORY "${opendoors_BINARY_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        add_library(OpenDoors::Static ALIAS opendoors_dos32s)
    endif()
endfunction()

if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
    if(NOT CMAKE_C_COMPILER_ID STREQUAL "OpenWatcom" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "The DOS build requires 32-bit Open Watcom (wcl386)")
    endif()
    pit_add_opendoors()
    # Older Watcom DOS graphics libraries only export the stack ABI.
    add_compile_options(-3s -za99 -j)
else()
    pit_add_opendoors()
    set(CMAKE_C_STANDARD 99)
    if(MSVC)
        set(CMAKE_C_STANDARD 11)
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    endif()
    set(CMAKE_C_STANDARD_REQUIRED ON)
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        add_compile_options(-fsigned-char)
    endif()
endif()

add_library(pit_xpdev STATIC
    src/xpdev/filewrap.c
    src/xpdev/genwrap.c
    src/xpdev/xpbeep.c
)
target_include_directories(pit_xpdev PUBLIC src/xpdev)
if(UNIX)
    if(APPLE)
        target_compile_definitions(pit_xpdev PUBLIC __unix__)
    endif()
    target_link_libraries(pit_xpdev PUBLIC m)
elseif(WIN32)
    target_link_libraries(pit_xpdev PUBLIC winmm)
endif()

if(CMAKE_C_BYTE_ORDER STREQUAL "BIG_ENDIAN")
    target_compile_definitions(pit_xpdev PUBLIC __BIG_ENDIAN__)
endif()

if(UNIX)
    check_symbol_exists(random "stdlib.h" HAS_RANDOM_FUNC)
    if(HAS_RANDOM_FUNC)
        target_compile_definitions(pit_xpdev PRIVATE HAS_RANDOM_FUNC)
    endif()
    target_compile_definitions(pit_xpdev PRIVATE HAS_DEV_URANDOM URANDOM_DEV="/dev/urandom")
    check_include_file(sys/soundcard.h PIT_HAVE_SYS_SOUNDCARD_H)
    if(PIT_HAVE_SYS_SOUNDCARD_H)
        target_compile_definitions(pit_xpdev PRIVATE SOUNDCARD_H_IN=1)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
        check_include_file(dev/speaker/speaker.h HAS_DEV_SPEAKER_SPEAKER_H)
        if(HAS_DEV_SPEAKER_SPEAKER_H)
            target_compile_definitions(pit_xpdev PRIVATE HAS_DEV_SPEAKER_SPEAKER_H)
        endif()
    endif()
endif()

add_library(pit417_store STATIC
    src/pit/crc.c
    src/pit/bulletin.c
    src/pit/data.c
    src/pit/players.c
)
target_include_directories(pit417_store PUBLIC src/pit)
target_link_libraries(pit417_store PUBLIC pit_xpdev)

add_executable(pbull src/pbull/main.c)
target_link_libraries(pbull PRIVATE pit417_store)

add_library(pit417_editor STATIC
    src/pit/editor.c
    src/pit/edfiles.c
    src/pit/text.c
)
target_link_libraries(pit417_editor PUBLIC pit417_store)

add_executable(control
    src/control/main.c
    src/control/store.c
)
target_link_libraries(control PRIVATE pit417_editor)

add_executable(pedit src/pedit/main.c)
target_link_libraries(pedit PRIVATE pit417_editor)

add_library(pit417_audio STATIC src/pit/audio.c)
target_link_libraries(pit417_audio PRIVATE pit417_store)
if(PIT_HAVE_SYS_SOUNDCARD_H)
    target_compile_definitions(pit417_audio PRIVATE PIT_HAVE_SYS_SOUNDCARD_H)
endif()
if(UNIX)
    find_package(SDL2 QUIET CONFIG)
    if(TARGET SDL2::SDL2)
        target_compile_definitions(pit417_audio PRIVATE PIT_HAVE_SDL_AUDIO)
        target_link_libraries(pit417_audio PRIVATE SDL2::SDL2)
    endif()
endif()

add_executable(pitedit src/pitedit/main.c)
target_link_libraries(pitedit PRIVATE pit417_editor pit417_audio)

add_executable(pitbuild src/pitbuild/main.c)
target_link_libraries(pitbuild PRIVATE pit417_editor)

add_executable(pit)
if(TARGET opendoors-local-display)
    add_dependencies(pit opendoors-local-display)
endif()
target_sources(pit PRIVATE
    src/pit/music.c
    src/pit/arena.c
    src/pit/combat.c
    src/pit/ega.c
    src/pit/ega_disp.c
    src/pit/ega_game.c
    src/pit/gambling.c
    src/pit/live.c
    src/pit/log.c
    src/pit/magic.c
    src/pit/multi.c
    src/pit/pterm.c
    src/pit/pterm_ui.c
    src/pit/pterm_od.c
    src/pit/rankings.c
    src/pit/session.c
    src/pit/tavern.c
    src/pit/text.c
)
target_link_libraries(pit PRIVATE pit417_store pit417_audio)
if(WIN32)
    target_link_libraries(pit PRIVATE OpenDoors::StaticConsole ws2_32)
    target_link_libraries(pit417_editor PUBLIC OpenDoors::StaticConsole ws2_32)
else()
    target_link_libraries(pit PRIVATE OpenDoors::Static)
    target_link_libraries(pit417_editor PUBLIC OpenDoors::Static)
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        target_link_libraries(pit PRIVATE graph)
    endif()
endif()

install(CODE [[
    set(pit_install_dir "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
    # Match the prefix literally when it contains glob characters.
    string(REGEX REPLACE "([][?*])" "[\\1]" pit_install_glob "${pit_install_dir}")
    file(GLOB pit_install_entries "${pit_install_glob}/*")
    if(pit_install_entries)
        message(FATAL_ERROR
            "The PIT game directory must be empty for a full install: ${pit_install_dir}\n"
            "Use --component Runtime to update an existing installation.")
    endif()
]] COMPONENT GameData)

if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
    file(TO_CMAKE_PATH "$ENV{WATCOM}" pit_watcom_root)
    install(PROGRAMS "${pit_watcom_root}/binw/dos4gw.exe"
        DESTINATION . RENAME DOS4GW.EXE COMPONENT Runtime)
endif()

install(TARGETS pit control pedit pitedit pitbuild pbull
    RUNTIME DESTINATION . COMPONENT Runtime)
if(TARGET opendoors-local-display)
    install(TARGETS opendoors-local-display RUNTIME DESTINATION . COMPONENT Runtime)
endif()

install(FILES COPYING data/LICENSE.DOC THIRDPAR.TXT DESTINATION . COMPONENT Runtime)
FetchContent_GetProperties(OpenDoors SOURCE_DIR pit_opendoors_dir)
install(FILES "${pit_opendoors_dir}/LICENSE"
    DESTINATION LICENSES RENAME OPENDOOR.TXT COMPONENT Runtime)
install(FILES src/xpdev/lgpl.txt DESTINATION LICENSES RENAME XPDEV.TXT COMPONENT Runtime)
if(TARGET st_console)
    install(FILES "${pit_opendoors_dir}/third_party/st_console/LICENSE"
        DESTINATION LICENSES RENAME SYNCTERM.TXT COMPONENT Runtime)
    install(FILES "${pit_opendoors_dir}/third_party/st_console/src/text/unicode_text/LICENSE.UNICODE"
        DESTINATION LICENSES RENAME UNICODE.TXT COMPONENT Runtime)
endif()

install(DIRECTORY data/ DESTINATION . COMPONENT GameData PATTERN "LICENSE.DOC" EXCLUDE)
install(DIRECTORY DESTINATION BATTLE COMPONENT GameData)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "DOS")
    install(FILES synchronet/install-xtrn.ini DESTINATION . COMPONENT GameData)
endif()

if(BUILD_TESTING)
    add_executable(pit417_ega_test tests/ega.c src/pit/ega.c)
    target_link_libraries(pit417_ega_test PRIVATE pit417_store)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ega-fixture")
    add_test(NAME pit.ega_scene COMMAND pit417_ega_test)
    set_tests_properties(pit.ega_scene PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ega-fixture")
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        set_target_properties(pit417_ega_test PROPERTIES OUTPUT_NAME egatest)
    endif()

    add_executable(pit417_pterm_test tests/pterm.c
        src/pit/crc.c src/pit/pterm.c)
    target_include_directories(pit417_pterm_test PRIVATE src/pit)
    add_test(NAME pit.pterm_transport COMMAND pit417_pterm_test)
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        set_target_properties(pit417_pterm_test PROPERTIES OUTPUT_NAME ptermt)
    endif()

    if(UNIX)
        find_package(Python3 QUIET COMPONENTS Interpreter)
        if(Python3_Interpreter_FOUND)
            add_test(NAME pit.playtime COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/playtime.py" "$<TARGET_FILE:pit>"
                "${CMAKE_CURRENT_SOURCE_DIR}/data")
        endif()
    endif()

    if(UNIX OR WIN32)
        add_executable(pit417_locking_test tests/locking.c src/pit/live.c src/control/store.c)
        target_include_directories(pit417_locking_test PRIVATE src/control)
        target_link_libraries(pit417_locking_test PRIVATE pit417_editor)
        add_test(NAME pit.file_locking COMMAND pit417_locking_test)
    endif()

    if(WIN32)
        add_executable(pit417_winsock_launcher tests/wslaunch.c)
        target_link_libraries(pit417_winsock_launcher PRIVATE ws2_32)

        add_executable(pit_windows_lock_test tests/winlock.c)
        target_link_libraries(pit_windows_lock_test PRIVATE pit_xpdev)
        add_test(NAME pit.windows_lock COMMAND pit_windows_lock_test)
    endif()

    add_executable(pit417_records_test tests/records.c src/pit/text.c)
    target_link_libraries(pit417_records_test PRIVATE pit417_store)
    add_test(NAME pit.records_417 COMMAND pit417_records_test)
    foreach(mode IN ITEMS single multiline)
        set(fixture "${CMAKE_CURRENT_BINARY_DIR}/player-store-${mode}")
        file(MAKE_DIRECTORY "${fixture}")
        add_test(NAME pit.player_store_${mode} COMMAND pit417_records_test "${mode}")
        set_tests_properties(pit.player_store_${mode} PROPERTIES WORKING_DIRECTORY "${fixture}")
    endforeach()
    if(CMAKE_SYSTEM_NAME STREQUAL "DOS")
        set_target_properties(pit417_records_test PROPERTIES OUTPUT_NAME pit417t)
    endif()
endif()
