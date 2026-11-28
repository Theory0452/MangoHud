// horizon-overlay: a standalone gamescope overlay that draws only the
// car-sickness horizon (see ../horizon.cpp) on top of whatever is running.
//
// It opens a full-screen, transparent window and marks it as gamescope's
// external overlay (the same mechanism Steam's performance overlay,
// mangoapp, uses), so it works with every game without injecting anything
// into it. Gamescope only shows one external overlay at a time, so Steam's
// performance overlay must be off for this to be visible.
//
// Gyro data comes from gyro_to_mangohud.py (run it alongside, e.g. via the
// horizon-overlay systemd user service). With no recent data the window
// stays fully transparent and the app idles.

#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "../horizon.h"

static volatile std::sig_atomic_t quit_requested = 0;
static void on_signal(int) { quit_requested = 1; }

static void set_cardinal(Display* dpy, Window win, const char* name, uint32_t value)
{
    Atom atom = XInternAtom(dpy, name, False);
    XChangeProperty(dpy, win, atom, XA_CARDINAL, 32, PropModeReplace,
                    reinterpret_cast<unsigned char*>(&value), 1);
}

// Size of the whole X screen (gamescope's output inside its Xwayland).
static void screen_size(Display* dpy, int& w, int& h)
{
    int scr = DefaultScreen(dpy);
    w = DisplayWidth(dpy, scr);
    h = DisplayHeight(dpy, scr);
    if (w <= 0 || h <= 0) { w = 1280; h = 800; }
}

int main()
{
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    // Gamescope's external overlays are X11 windows on its Xwayland, so never
    // let GLFW pick Wayland (e.g. from a stale WAYLAND_DISPLAY).
#ifdef GLFW_PLATFORM_X11
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
#endif
    if (!glfwInit()) {
        fprintf(stderr, "horizon-overlay: glfwInit failed (is DISPLAY set?)\n");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    glfwWindowHint(GLFW_DEPTH_BITS, 0);
    glfwWindowHint(GLFW_STENCIL_BITS, 0);

    Display* dpy = glfwGetX11Display();
    int width = 1280, height = 800;
    if (dpy)
        screen_size(dpy, width, height);

    GLFWwindow* window = glfwCreateWindow(width, height, "horizon-overlay", nullptr, nullptr);
    if (!window) {
        fprintf(stderr, "horizon-overlay: could not create window\n");
        glfwTerminate();
        return 1;
    }
    Window xwin = glfwGetX11Window(window);
    if (dpy && xwin) {
        // Draw as gamescope's external overlay, never take input focus.
        set_cardinal(dpy, xwin, "GAMESCOPE_EXTERNAL_OVERLAY", 1);
        set_cardinal(dpy, xwin, "GAMESCOPE_NO_FOCUS", 1);
        XSync(dpy, False);
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);  // vsync

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplGlfw_InitForOpenGL(window, false);  // don't grab input callbacks
    ImGui_ImplOpenGL3_Init("#version 130");

    bool was_drawing = true;  // clear once at startup
    auto last_size_check = std::chrono::steady_clock::now();
    while (!quit_requested && !glfwWindowShouldClose(window)) {
        glfwPollEvents();

        // Follow resolution changes (e.g. docking to an external display).
        auto now = std::chrono::steady_clock::now();
        if (dpy && now - last_size_check > std::chrono::seconds(2)) {
            last_size_check = now;
            int w, h;
            screen_size(dpy, w, h);
            if (w != width || h != height) {
                width = w;
                height = h;
                glfwSetWindowSize(window, width, height);
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        bool drawing = render_horizon_overlay();
        ImGui::Render();

        if (drawing || was_drawing) {
            int fb_w, fb_h;
            glfwGetFramebufferSize(window, &fb_w, &fb_h);
            glViewport(0, 0, fb_w, fb_h);
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glfwSwapBuffers(window);
        }
        if (!drawing) {
            // Nothing to show (gyro script not running): stay transparent
            // and check again shortly, without burning GPU time.
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        was_drawing = drawing;
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
