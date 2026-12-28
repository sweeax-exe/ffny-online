// The launcher off Windows: the settings screen in a window of its own, before the game starts.
//
// The same screen as the Windows launcher (pc_ui.cpp), in an SDL window with SDL's renderer (Metal
// on a Mac) in place of Direct3D 11. The game's own window and Vulkan device do not exist yet, and
// on macOS a window's events can only be read on the process's first thread, so this runs there:
// pc_launcher_run hands the work to that thread (host_posix_call_on_main) and waits. The thread's
// ordinary event loop is not running meanwhile, so this one reads the events itself. The pads come
// from the host input layer, which pc_settings.c starts before this runs.
//
// Two test hooks, both off unless named, because the window cannot be looked at on a machine with
// nobody at it (a locked screen, a remote run):
//   RECOMP_LAUNCHER_SCRIPT   "<ms>:move:<x>:<y>;<ms>:click:<x>:<y>;<ms>:shot:<file.bmp>;<ms>:play;<ms>:quit", times
//                            from the window's first frame, in window points
//   Named controls: "<ms>:ui:<id>" clicks; "<ms>:hover:<id>" hovers, revealing scrolled controls.
//   "<ms>:uiopt:<id>" clicks it if it is there and says nothing if not: a control that only exists in
//   one layout, such as the On/Off item of an on/off choice (`<section>.<key>.on`), which a narrow or
//   large-text window shows in place of a checkbox.
//   RECOMP_WINDOW_SHOT       a file to write the first full frame to, as a BMP

#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "imgui.h"
#include "imgui_impl_sdlrenderer3.h"

// The launcher's pictures and the community gallery's (PNG, and JPEG for the backgrounds).
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_FAILURE_STRINGS
#include "../../tools/xboxrecomp/src/nv2a/stb/stb_image.h"

extern "C" {
#include "recomp_settings.h"
#include "input_host.h"
}
#include "pc_input.h"
#include "pc_settings.h"
#include "pc_ui.h"
#include "pc_ui_actions.h"
#include "pc_ui_internal.h"

extern "C" void host_posix_call_on_main(void (*fn)(void *), void *arg);
extern "C" int host_posix_have_video(void);

namespace {

// Steam's Gaming Mode has no keyboard: a text field (name, password, code) opens Steam's own on the way in. SDL would open
// it for the whole launcher, which takes text all the time. STEAM + X opens it by hand anywhere.
void steam_keyboard(bool wanted)
{
    static bool was;
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (wanted && !was && (getenv("GAMESCOPE_WAYLAND_DISPLAY") || (desktop && strstr(desktop, "gamescope"))))
    {
        bool ok = SDL_OpenURL("steam://open/keyboard");
        fprintf(stderr, "[UI] text field: Steam's keyboard %s\n", ok ? "asked for" : SDL_GetError());
    }
    was = wanted;
}

struct ScriptStep {
    unsigned long long at_ms;
    enum Kind
    {
        CLICK,
        TARGET,
        HOVER,
        RESIZE,
        MOVE,
        SHOT,
        PLAY,
        QUIT
    } kind;
    float x, y;
    std::string file;
    bool done;
    unsigned attempts = 0;
    bool optional = false;
};

std::vector<ScriptStep> parse_script(const char *text)
{
    std::vector<ScriptStep> steps;
    std::string all = text ? text : "";
    size_t pos = 0;
    while (pos < all.size()) {
        size_t end = all.find(';', pos);
        std::string item = all.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? all.size() : end + 1;
        ScriptStep st = {};
        char kind[16] = {}, file[512] = {};
        unsigned long long ms = 0;
        float x = 0, y = 0;
        if (sscanf(item.c_str(), "%llu:%15[a-z]:%f:%f", &ms, kind, &x, &y) >= 2) {
            st.at_ms = ms;
            st.x = x;
            st.y = y;
            if ((!strcmp(kind, "ui") || !strcmp(kind, "uiopt") || !strcmp(kind, "hover")) &&
                sscanf(item.c_str(), "%llu:%*[^:]:%511[^;]", &ms, file) == 2)
            {
                st.kind = !strcmp(kind, "hover") ? ScriptStep::HOVER : ScriptStep::TARGET;
                st.file = file;
                st.optional = !strcmp(kind, "uiopt");
            }
            else if (!strcmp(kind, "resize"))
                st.kind = ScriptStep::RESIZE;
            else if (!strcmp(kind, "click"))
                st.kind = ScriptStep::CLICK;
            else if (!strcmp(kind, "move")) st.kind = ScriptStep::MOVE;
            else if (!strcmp(kind, "play")) st.kind = ScriptStep::PLAY;
            else if (!strcmp(kind, "quit")) st.kind = ScriptStep::QUIT;
            else if (!strcmp(kind, "shot") && sscanf(item.c_str(), "%llu:shot:%511[^;]", &ms, file) == 2) {
                st.kind = ScriptStep::SHOT;
                st.file = file;
            } else continue;
            steps.push_back(st);
        }
    }
    return steps;
}

void save_frame(SDL_Renderer *renderer, const char *path)
{
    SDL_Surface *pixels = SDL_RenderReadPixels(renderer, nullptr);
    if (!pixels) {
        fprintf(stderr, "[UI] launcher: cannot read the frame: %s\n", SDL_GetError());
        return;
    }
    if (SDL_SaveBMP(pixels, path))
        fprintf(stderr, "[UI] launcher: frame written to %s (%dx%d)\n", path, pixels->w, pixels->h);
    else
        fprintf(stderr, "[UI] launcher: cannot write %s: %s\n", path, SDL_GetError());
    SDL_DestroySurface(pixels);
}

// ---- the launcher's artwork, as pc_launcher.cpp loads it on Windows: read from the source tree at run
// time, never built into the executable; a tree without it gets the launcher without pictures.

struct Art {
    SDL_Texture *texture = nullptr;
    int width = 0, height = 0;
};
SDL_Renderer *g_renderer;
std::vector<SDL_Texture *> g_pictures;                  // all released when the launcher closes

SDL_Texture *picture(unsigned char *pixels, int w, int h)
{
    SDL_Texture *texture = nullptr;
    if (pixels && w > 0 && h > 0 && w <= 8192 && h <= 8192)
        texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (texture) {
        SDL_UpdateTexture(texture, nullptr, pixels, w * 4);
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
        g_pictures.push_back(texture);
    }
    if (pixels) stbi_image_free(pixels);
    return texture;
}

Art load_art(const char *name)
{
    Art art;
    int channels = 0;
    std::string path = std::string("ffny-branding/") + name;    // the working directory is the source tree
    unsigned char *pixels = stbi_load(path.c_str(), &art.width, &art.height, &channels, 4);
    art.texture = picture(pixels, art.width, art.height);
    return art;
}

ImTextureID png_texture(const void *png, int len, int *out_w, int *out_h)
{
    int w = 0, h = 0, channels = 0;
    if (!png || len < 8 || g_pictures.size() >= 68 ||
        !stbi_info_from_memory((const stbi_uc *)png, len, &w, &h, &channels) || w > 2048 || h > 2048) return 0;
    SDL_Texture *texture = picture(stbi_load_from_memory((const stbi_uc *)png, len, &w, &h, &channels, 4), w, h);
    if (texture && out_w) *out_w = w;
    if (texture && out_h) *out_h = h;
    return (ImTextureID)(intptr_t)texture;
}

void launcher_main(void *arg)
{
    int *result = (int *)arg;
    *result = 1;                                        // no window: do not hold the game back

    SDL_Window *window = SDL_CreateWindow("FFNY Online", 1100, 688,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) {
        fprintf(stderr, "[UI] launcher: no window (%s); starting the game\n", SDL_GetError());
        return;
    }
    SDL_Renderer *renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        fprintf(stderr, "[UI] launcher: no renderer (%s); starting the game\n", SDL_GetError());
        SDL_DestroyWindow(window);
        return;
    }
    SDL_SetRenderVSync(renderer, 1);
    SDL_SetWindowMinimumSize(window, 640, 480);

    ui_lock();
    ui_context_begin(window);
    ImGui_ImplSDLRenderer3_Init(renderer);
    g_renderer = renderer;
    Art logo = load_art("logo-512.png"), backdrop = load_art("launcher-bg.jpg"), blurred = load_art("launcher-bg-blur.jpg");
    ui_set_launcher_art(0, 0, 0, (ImTextureID)(intptr_t)logo.texture, (float)logo.width, (float)logo.height);
    ui_set_launcher_backdrop((ImTextureID)(intptr_t)backdrop.texture, (float)backdrop.width, (float)backdrop.height,
                             (ImTextureID)(intptr_t)blurred.texture, (float)blurred.width, (float)blurred.height);
    ui_set_png_loader(png_texture);
    fprintf(stderr, "[UI] launcher artwork: logo %s, background %s\n", logo.texture ? "loaded" : "not found",
            backdrop.texture && blurred.texture ? "loaded" : "not found");
    ui_unlock();
    SDL_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD, "0");      // not over the whole launcher: steam_keyboard asks at a text field
    SDL_StartTextInput(window);
    SDL_RaiseWindow(window);
    fprintf(stderr, "[UI] launcher shown\n");
    fflush(stderr);

    const char *shot_first = getenv("RECOMP_WINDOW_SHOT");
    std::vector<ScriptStep> script = parse_script(getenv("RECOMP_LAUNCHER_SCRIPT"));
    unsigned long long start = SDL_GetTicks();
    unsigned frames = 0;
    bool open_setup = false;
    bool done = false;
    std::string shot_file;
    *result = 1;
    while (!done) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                done = true;
                *result = 0;
            } else if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
                pc_input_set_focus(1);
            } else if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
                pc_input_set_focus(0);
            }
            ui_lock();
            if (!ui_capture_sdl_event(&e)) ui_sdl_event(&e, 1.0f, 1.0f);
            ui_unlock();
        }
        if (done) break;
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) { SDL_Delay(50); continue; }

        // Scripted input: a click is a pointer move, a press a moment later and a release a tenth of a
        // second after that, as a mouse makes it; the screen reacts to the pointer arriving first.
        unsigned long long now = SDL_GetTicks() - start;
        static float click_x, click_y;
        static unsigned long long press_at, release_at;
        if (press_at && now >= press_at) {
            SDL_Event down;
            SDL_zero(down);
            down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            down.button.button = SDL_BUTTON_LEFT;
            down.button.x = click_x; down.button.y = click_y;
            ui_lock();
            if (!ui_capture_sdl_event(&down)) ui_sdl_event(&down, 1.0f, 1.0f);
            ui_unlock();
            press_at = 0;
        }
        if (release_at && now >= release_at) {
            SDL_Event up;
            SDL_zero(up);
            up.type = SDL_EVENT_MOUSE_BUTTON_UP;
            up.button.button = SDL_BUTTON_LEFT;
            up.button.x = click_x; up.button.y = click_y;
            ui_lock(); ui_sdl_event(&up, 1.0f, 1.0f); ui_unlock();
            release_at = 0;
        }
        for (ScriptStep &st : script) {
            if (st.done || now < st.at_ms) continue;
            if (st.kind == ScriptStep::SHOT && frames < 3) continue;       // after the screen has been drawn
            st.done = true;
            if (st.kind == ScriptStep::TARGET || st.kind == ScriptStep::HOVER)
            {
                ui_lock();
                bool found = ui_test_target(st.file.c_str(), &st.x, &st.y);
                ui_unlock();
                if (!found)
                {
                    if (++st.attempts < 12)
                    {
                        st.done = false;
                        st.at_ms = now + 200;
                    }
                    else if (!st.optional)
                        fprintf(stderr, "[UI] script target missing: %s\n", st.file.c_str());
                    continue;
                }
            }
            if (st.kind == ScriptStep::RESIZE)
                SDL_SetWindowSize(window, (int)st.x, (int)st.y);
            else if (st.kind == ScriptStep::CLICK || st.kind == ScriptStep::TARGET)
            {
                SDL_Event m;
                SDL_zero(m);
                m.type = SDL_EVENT_MOUSE_MOTION;
                m.motion.x = st.x;
                m.motion.y = st.y;
                ui_lock();
                ui_sdl_event(&m, 1.0f, 1.0f);
                ui_unlock();
                click_x = st.x;
                click_y = st.y;
                press_at = now + 60;
                release_at = now + 160;
            }
            else if (st.kind == ScriptStep::MOVE || st.kind == ScriptStep::HOVER)
            {
                SDL_Event m;
                SDL_zero(m);
                m.type = SDL_EVENT_MOUSE_MOTION;
                m.motion.x = st.x;
                m.motion.y = st.y;
                ui_lock();
                ui_sdl_event(&m, 1.0f, 1.0f);
                ui_unlock();
            }
            else if (st.kind == ScriptStep::PLAY)
            {
                done = true;
                *result = 1;
            }
            else if (st.kind == ScriptStep::QUIT)
            {
                done = true; *result = 0;
            }
            else if (st.kind == ScriptStep::SHOT)
            {
                shot_file = st.file;                    // written after this frame is drawn
            }
        }
        if (done) break;

        int w = 0, h = 0;
        SDL_GetWindowSize(window, &w, &h);
        float density = SDL_GetWindowPixelDensity(window);
        ui_lock();
        ui_apply_scale(window);
        ui_feed_gamepad((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0);   // not another window's presses
        ImGui_ImplSDLRenderer3_NewFrame();
        ui_sdl_frame((float)w, (float)h, density);
        ImGui::NewFrame();
        UiResult res = ui_draw(UI_LAUNCHER, 0, 0, (float)w, (float)h);
        ImGui::Render();
        steam_keyboard(ImGui::GetIO().WantTextInput);
        SDL_SetRenderScale(renderer, density, density);
        SDL_SetRenderDrawColorFloat(renderer, 0.07f, 0.06f, 0.06f, 1.0f);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        ui_unlock();
        if (shot_first && frames == 4) save_frame(renderer, shot_first);
        if (!shot_file.empty()) { save_frame(renderer, shot_file.c_str()); shot_file.clear(); }
        SDL_RenderPresent(renderer);
        frames++;
        SDL_Delay(1);
        if (res.play) { done = true; *result = 1; }
        if (res.leave)
        {
            done = true;
            *result = 0;
            open_setup = res.setup;
        }
    }

    ui_lock();
    ui_set_launcher_art(0, 0, 0, 0, 0, 0);
    ui_set_launcher_backdrop(0, 0, 0, 0, 0, 0);
    ui_set_png_loader(nullptr);
    for (SDL_Texture *texture : g_pictures) SDL_DestroyTexture(texture);
    g_pictures.clear();
    ImGui_ImplSDLRenderer3_Shutdown();
    ui_context_end();
    ui_unlock();
    SDL_StopTextInput(window);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    fprintf(stderr, "[UI] launcher closed: %s\n", *result ? "play" : "quit");
    fflush(stderr);
    if (open_setup)
        pcui::setup_launch();
}

} // namespace

extern "C" int pc_launcher_run(void)
{
    int result = 1;
    if (!host_posix_have_video()) {
        fprintf(stderr, "[UI] launcher: no display; starting the game\n");
        return 1;
    }
    host_posix_call_on_main(launcher_main, &result);
    return result;
}
