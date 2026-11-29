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

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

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
// Asks the X server every time: DisplayWidth()/DisplayHeight() only
// return the size from when we connected, and gamescope can resize its
// Xwayland after this service has started.
static void screen_size(Display* dpy, int& w, int& h)
{
    Window root;
    int x, y;
    unsigned int rw = 0, rh = 0, border, depth;
    if (XGetGeometry(dpy, DefaultRootWindow(dpy), &root, &x, &y, &rw, &rh, &border, &depth)
        && rw > 0 && rh > 0) {
        w = static_cast<int>(rw);
        h = static_cast<int>(rh);
    } else {
        w = 1280;
        h = 800;
    }
}

// Size of the picture gamescope actually sends to the display.
//
// Gamescope draws external overlays pixel for pixel (scale 1, from the
// top-left corner), and the overlay's contents can't extend past Steam's
// X screen. So when Steam's X screen is smaller than the display (e.g.
// Steam UI at 1080p on a 1440p monitor) the overlay only covers the
// top-left part, whatever size the window is. This is only used to log
// that mismatch.
//
// Reads the active display mode straight from the kernel (read-only DRM
// queries, no DRM master needed). HORIZON_OUTPUT_SIZE=WxH overrides it.
static bool output_size(int& w, int& h)
{
    if (const char* env = getenv("HORIZON_OUTPUT_SIZE")) {
        int ew, eh;
        if (sscanf(env, "%dx%d", &ew, &eh) == 2 && ew > 0 && eh > 0) {
            w = ew;
            h = eh;
            return true;
        }
    }
    static int fd = -2;
    if (fd == -2) {
        fd = -1;
        for (int i = 0; i < 4 && fd < 0; i++) {
            std::string path = "/dev/dri/card" + std::to_string(i);
            int f = open(path.c_str(), O_RDONLY | O_CLOEXEC);
            if (f < 0)
                continue;
            drm_mode_card_res res {};
            if (ioctl(f, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0 && res.count_crtcs > 0)
                fd = f;
            else
                close(f);
        }
    }
    if (fd < 0)
        return false;

    drm_mode_card_res res {};
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 || res.count_crtcs == 0)
        return false;
    std::vector<uint32_t> crtcs(res.count_crtcs);
    res = {};
    res.count_crtcs = static_cast<uint32_t>(crtcs.size());
    res.crtc_id_ptr = reinterpret_cast<uintptr_t>(crtcs.data());
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0)
        return false;

    // Gamescope drives one display; if several are lit, take the biggest.
    int best_w = 0, best_h = 0;
    for (uint32_t i = 0; i < res.count_crtcs && i < crtcs.size(); i++) {
        drm_mode_crtc crtc {};
        crtc.crtc_id = crtcs[i];
        if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &crtc) != 0 || !crtc.mode_valid)
            continue;
        int mw = crtc.mode.hdisplay, mh = crtc.mode.vdisplay;
        if (mh > mw)  // the Deck's panel is mounted sideways; gamescope rotates it
            std::swap(mw, mh);
        if (mw * mh > best_w * best_h) {
            best_w = mw;
            best_h = mh;
        }
    }
    if (best_w <= 0 || best_h <= 0)
        return false;
    w = best_w;
    h = best_h;
    return true;
}

// The overlay window always matches Steam's X screen (see above).
static void overlay_size(Display* dpy, int& w, int& h)
{
    screen_size(dpy, w, h);
}

static void log_sizes(int w, int h)
{
    int ow, oh;
    if (output_size(ow, oh) && (ow != w || oh != h))
        fprintf(stderr, "horizon-overlay: X screen %dx%d, display %dx%d: "
                "gamescope only shows the overlay on the top-left %dx%d\n",
                w, h, ow, oh, w, h);
    else
        fprintf(stderr, "horizon-overlay: X screen %dx%d\n", w, h);
}

int main()
{
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    // Gamescope's external overlays are X11 windows on its Xwayland, so never
    // let GLFW pick Wayland (e.g. from a stale WAYLAND_DISPLAY).
    // (Numeric values so this also builds against GLFW 3.3 headers; GLFW
    // 3.3 at runtime just ignores the unknown hint.)
    glfwInitHint(0x00050003 /* GLFW_PLATFORM */, 0x00060004 /* GLFW_PLATFORM_X11 */);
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
    if (dpy) {
        overlay_size(dpy, width, height);
        log_sizes(width, height);
    }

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
            overlay_size(dpy, w, h);
            if (w != width || h != height) {
                log_sizes(w, h);
                width = w;
                height = h;
                glfwSetWindowPos(window, 0, 0);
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
