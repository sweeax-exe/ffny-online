# The Linux setup's window (src/app_linux/main.cpp), on its own: it needs SDL3 and Dear ImGui only, never
# the game or the toolkit. scripts/build-app-linux.sh builds it with the setup's own compiler and SDL3.
cmake_minimum_required(VERSION 3.20)
project(ffny_setup C CXX)
set(IMGUI_DIR "" CACHE PATH "Dear ImGui's source (the setup payload's source/setup-deps/imgui/...)")
if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
    message(FATAL_ERROR "Set IMGUI_DIR to Dear ImGui's source folder")
endif()
find_package(SDL3 REQUIRED CONFIG)
add_executable(ffny-setup main.cpp ui.cpp setup.cpp ../app/app_os.cpp
    ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_compile_features(ffny-setup PRIVATE cxx_std_17)
target_include_directories(ffny-setup PRIVATE ../app ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(ffny-setup PRIVATE IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_DEMO_WINDOWS)
target_link_libraries(ffny-setup PRIVATE SDL3::SDL3)
