cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
project(DefJamSetup LANGUAGES CXX RC)
if(NOT WIN32)
    message(FATAL_ERROR "Windows setup first; macOS/Linux installers are to-dos")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# The shield icon and the file properties, with the version of the source this setup carries.
include(../cmake/windows_resource.cmake)
file(STRINGS ../CMakeLists.txt version_line REGEX "^project[(]defjam_recomp VERSION [0-9.]+")
string(REGEX REPLACE ".*VERSION ([0-9.]+).*" "\\1" DEFJAM_VERSION "${version_line}")
defjam_windows_resource(LAUNCHER_RC NAME DefJamLauncher VERSION ${DEFJAM_VERSION}
                        DESCRIPTION "Def Jam: Fight for NY - Recompiled launcher")
defjam_windows_resource(SETUP_RC NAME DefJamSetup VERSION ${DEFJAM_VERSION}
                        DESCRIPTION "Def Jam: Fight for NY - Recompiled setup")
add_executable(DefJamLauncher WIN32 main.cpp app.manifest "${LAUNCHER_RC}")
target_compile_definitions(DefJamLauncher PRIVATE DEFJAM_LAUNCHER_ONLY UNICODE _UNICODE NOMINMAX)
target_link_libraries(DefJamLauncher PRIVATE comctl32 shell32 ole32 uuid bcrypt)
target_compile_options(DefJamLauncher PRIVATE /utf-8)
# "Where do you want to play?": the start page with Windows PC, Xbox (Dev Mode), Linux / Steam Deck and Mac
# (wizard_platforms.inc). Off until those versions work: setup then starts at "Your game", as before.
option(FFNY_PLATFORMS "Setup starts with the choice of platform" OFF)
set(SETUP_PAYLOAD "" CACHE FILEPATH "Verified payload ZIP to embed in the setup executable")
if(SETUP_PAYLOAD)
    file(TO_CMAKE_PATH "${SETUP_PAYLOAD}" PAYLOAD_PATH)
    file(SHA256 "${SETUP_PAYLOAD}" PAYLOAD_SHA256)
    configure_file(payload.rc.in payload.rc @ONLY)
    # The wizard draws its headings in Anton, loaded from these resources (nothing is installed).
    set(ANTON_FONT "${CMAKE_CURRENT_SOURCE_DIR}/../ffny-branding/fonts/Anton-Regular.ttf")
    set(ANTON_LICENCE "${CMAKE_CURRENT_SOURCE_DIR}/../ffny-branding/fonts/OFL.txt")
    cmake_path(NORMAL_PATH ANTON_FONT)
    cmake_path(NORMAL_PATH ANTON_LICENCE)
    configure_file(wizard.rc.in wizard.rc @ONLY)
    add_executable(DefJamSetup WIN32 main.cpp wizard.cpp unzip.cpp app.manifest "${SETUP_RC}"
                   "${CMAKE_CURRENT_BINARY_DIR}/payload.rc" "${CMAKE_CURRENT_BINARY_DIR}/wizard.rc")
    target_compile_definitions(DefJamSetup PRIVATE UNICODE _UNICODE NOMINMAX PAYLOAD_SHA256=L"${PAYLOAD_SHA256}")
    target_link_libraries(DefJamSetup PRIVATE comctl32 shell32 ole32 uuid bcrypt d2d1 dwrite windowscodecs dwmapi uxtheme)
    target_compile_options(DefJamSetup PRIVATE /utf-8)
    if(FFNY_PLATFORMS)
        # Whether there is a Mac setup to download, and where: platforms.json says so, nothing else does.
        # Any status but "published" shows the Mac as in testing, without a link.
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS platforms.json)
        file(READ platforms.json platforms)
        string(JSON mac_status GET "${platforms}" macos-arm64 status)
        string(JSON mac_page GET "${platforms}" macos-arm64 page)
        string(COMPARE EQUAL "${mac_status}" "published" mac_published)
        target_compile_definitions(DefJamSetup PRIVATE FFNY_PLATFORMS=1 MAC_SETUP_PUBLISHED=${mac_published}
                                   MAC_SETUP_PAGE="${mac_page}")
    endif()
endif()
