#
# Maczee -- winzee's taskbar for macOS: one DIL app (an agent: no Dock icon,
# no menu bar of its own) with a bar along an edge of every screen, the apps
# menu, the popup menus and the settings window.
#
#     ./build.sh          (= <DIL checkout>/build.sh --platform macos --project .)
#
cmake_minimum_required(VERSION 3.22)

# Which DIL: find-dil.cmake (a copy of DIL's, at maczee's root) finds the checkout -- -DDIL_ROOT,
# DIL_ROOT, the dil-root.txt at maczee's root, else a DIL checkout above or a dil/
# beside -- and includes its dil-use.cmake, which reads Manifest.json's "dil" ("local": that
# checkout's working tree). Before project(): it picks the toolchain file too. Sets DIL_DIR.
include(${CMAKE_CURRENT_SOURCE_DIR}/find-dil.cmake)
project(maczee LANGUAGES CXX C)

set(DIL_APP_NAME maczee)

include(${DIL_DIR}/CMakeLists.txt)

if(NOT APPLE OR IOS)
    message(FATAL_ERROR "maczee is a macOS app: build it with build.sh")
endif()

dil_app(
    SOURCES
        main.cpp
        src/api.cpp
        src/api_apps.cpp
        src/api_clock.cpp
        src/api_host.cpp
        src/api_jumps.cpp
        src/api_pins.cpp
        src/api_settings.cpp
        src/api_tasks.cpp
        src/app.cpp
        src/apps.cpp
        src/backup.cpp
        src/bar_window.mm
        src/clock.cpp
        src/engine/app_scanner.mm
        src/engine/fuzzy.cpp
        src/engine/icons.mm
        src/engine/window_tracker.mm
        src/jumps.cpp
        src/log_file.cpp
        src/mac/apps_mac.mm
        src/mac/system.mm
        src/pins.cpp
        src/settings.cpp
        src/settings_ui.cpp
        src/store.cpp
        src/tasks.cpp
        src/thumbs.mm
        src/work.cpp
        src/workarea.cpp
    # maczee.db: every statement, checked against the schema when dilc builds.
    QUERIES   ${CMAKE_CURRENT_SOURCE_DIR}/src/maczee.qry
    STYLE     cupertino
    DIL       ${CMAKE_CURRENT_SOURCE_DIR}/ui/shell.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/bar.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/taskbutton.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/taskghost.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/stackitem.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/progressfill.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/windowmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/menus.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/appsmenu.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/settings.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/nameask.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/pinoptions.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/groupoptions.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/groupapp.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/searchclear.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/permissioncard.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/glyph.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/globals.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_host.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_tasks.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_pins.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_clock.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_jumps.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_apps.dil
              ${CMAKE_CURRENT_SOURCE_DIR}/ui/api_settings.dil
    NAMESPACE ui
    ICONS     ${CMAKE_CURRENT_SOURCE_DIR}/ui/icons
    INCLUDES  ${CMAKE_CURRENT_SOURCE_DIR}
    LIBS      "-framework ApplicationServices" "-framework Carbon" "-framework ServiceManagement"
              "-framework UniformTypeIdentifiers" "-weak_framework ScreenCaptureKit")
