// Car-sickness horizon overlay, shared by the MangoHud layer (drawn inside
// games) and the standalone horizon-overlay app (a gamescope overlay).
//
// The scene is a flat, undistorted picture: a horizon with a dark teal
// "water" tint below it and a staggered grid of teal dots. The screen is a
// window onto it: rolling the Deck rotates the whole picture, pitching moves
// it up/down, turning (yaw) slides it sideways, and speeding up / braking
// shifts it down / up and makes the dots swell. Looks (colours, dot sizes,
// water fade) match KineStop's default theme, measured from a recording.
//
// Data comes from gyro_to_mangohud.py via /tmp/mangohud_custom (or the
// file named by MANGOHUD_HORIZON_FILE):
//   UX/UY/UZ - "up" in the Deck's frame, relative to the calibrated
//              holding position (X right, Y up the screen, Z toward you)
//   YAW      - heading in degrees, 0..360 (turning left increases it)
//   LF / LX  - forward / sideways acceleration in g
//   P / R    - pitch / roll in degrees (only used if UX/UY/UZ are missing)

#include "horizon.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <imgui.h>
#include <string>
#include <sys/stat.h>

// ---- colour & opacity (set from the Decky plugin) ---------------------
// ~/.config/horizon-overlay/style.conf, e.g.
//   color=0,144,165     R,G,B (0-255) for the dots and the water
//   opacity=75          dot opacity in percent; the water keeps the same
//                       proportion (about a third of the dots)
// Re-read whenever it changes, so edits show up live.
struct HorizonStyle {
    int r = 0, g = 144, b = 165;  // KineStop teal
    int opacity = 77;             // 196/255, KineStop's look
};

static std::string style_path()
{
    if (const char* p = getenv("HORIZON_STYLE_FILE"); p && *p)
        return p;
    if (const char* x = getenv("XDG_CONFIG_HOME"); x && *x)
        return std::string(x) + "/horizon-overlay/style.conf";
    if (const char* h = getenv("HOME"); h && *h)
        return std::string(h) + "/.config/horizon-overlay/style.conf";
    return "";
}

static const HorizonStyle& current_style()
{
    static HorizonStyle style;
    static const std::string path = style_path();
    static auto last_check = std::chrono::steady_clock::time_point{};
    static struct timespec last_mtime {};
    static off_t last_size = -1;

    auto now = std::chrono::steady_clock::now();
    if (path.empty() || now - last_check < std::chrono::milliseconds(500))
        return style;
    last_check = now;

    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        if (last_size != -1)
            style = HorizonStyle{};  // file removed: back to defaults
        last_size = -1;
        return style;
    }
    if (st.st_size == last_size && st.st_mtim.tv_sec == last_mtime.tv_sec &&
        st.st_mtim.tv_nsec == last_mtime.tv_nsec)
        return style;
    last_size = st.st_size;
    last_mtime = st.st_mtim;

    HorizonStyle s;
    if (FILE* f = fopen(path.c_str(), "r")) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            int r, g, b, o;
            if (sscanf(line, " color = %d , %d , %d", &r, &g, &b) == 3) {
                s.r = std::clamp(r, 0, 255);
                s.g = std::clamp(g, 0, 255);
                s.b = std::clamp(b, 0, 255);
            } else if (sscanf(line, " opacity = %d", &o) == 1) {
                s.opacity = std::clamp(o, 0, 100);
            }
        }
        fclose(f);
    }
    style = s;
    return style;
}

bool render_horizon_overlay()
{
    // ---- look & feel ------------------------------------------------
    // One colour for everything, as in KineStop (teal by default; see
    // style.conf above). Lower alpha = more see-through.
    const HorizonStyle& style = current_style();
    const float dot_alpha = 255.0f * style.opacity / 100.0f;
    const ImU32 dot_color   = IM_COL32(style.r, style.g, style.b, (int)(dot_alpha + 0.5f));
    // At the surface; fades to 0 at the screen bottom. KineStop's water
    // is 62/196 as opaque as its dots.
    const ImU32 water_color = IM_COL32(style.r, style.g, style.b, (int)(dot_alpha * 62.0f / 196.0f + 0.5f));
    // Sizes are fractions of the screen's short side (its height on the
    // Deck), as seen when the Deck is level.
    const float col_spacing_frac  = 0.19f;   // distance between dots in a row
    const float row_spacing_frac  = 0.26f;   // distance between rows
    const float dot_radius_frac   = 0.022f;  // dot radius on the horizon row
    const float row_shrink        = 0.65f;   // each row away from the horizon is this much smaller
    // Virtual camera focal length (fraction of the short side). Bigger =
    // narrower view, so the scene moves more for the same rotation.
    const float focal_frac        = 0.9f;
    const float forward_pixels_per_g_frac = 0.6f;  // of screen height
    const float forward_max_frac = 0.08f;          // of screen height
    // Braking moves the scene further (it rises) than speeding up.
    const float brake_pixels_per_g_frac = 1.2f;    // of screen height
    const float brake_max_frac = 0.20f;            // of screen height
    // Smoothing (higher = snappier, lower = smoother). Pitch is not
    // smoothed; acceleration, roll and yaw are.
    const float accel_smoothing_speed = 8.0f;
    const float roll_smoothing_speed  = 15.0f;
    const float yaw_smoothing_speed   = 15.0f;
    // Escape hatches if a direction ever looks backwards on real hardware:
    // flip the tilt (roll) or the turn (yaw) direction.
    const bool invert_roll = false;
    const bool invert_yaw  = false;

    // Dot size follows forward/backward acceleration proportionally (more
    // push = bigger dots) and pulses when it changes quickly (jolts,
    // sudden braking). Rotation (roll, yaw, pitch) never changes the size.
    const float motion_size_boost   = 2.0f;   // size multiplier at full motion
    const float motion_full_accel_g = 0.20f;  // acceleration for full size
    const float motion_deadzone_g   = 0.012f; // ignore sensor noise
    const float motion_full_jerk_gps = 0.6f;  // change in acceleration (g per second) for full size
    const float motion_deadzone_jerk_gps = 0.10f;
    // false = only forward/backward acceleration changes the size, so car
    // turns (which come with a sideways push) leave the dots normal size.
    const bool size_includes_sideways = false;
    const float motion_rise_speed   = 14.0f;  // how fast dots grow
    const float motion_fall_speed   = 5.0f;   // how fast they shrink back

    // Keep the last good values so a failed or partial read doesn't
    // snap things back to center for a frame.
    static float target_up[3] = { 0.0f, 1.0f, 0.0f };
    static float up[3] = { 0.0f, 1.0f, 0.0f };
    static float target_yaw = 0.0f, target_forward = 0.0f, target_lateral = 0.0f;
    static float yaw = 0.0f, forward = 0.0f, lateral = 0.0f;
    static float motion_level = 0.0f;  // 0 = calm, 1 = strong motion
    static bool have_yaw = false;
    static auto last_time = std::chrono::steady_clock::now();

    // MANGOHUD_HORIZON_FILE can point at a different data file (handy
    // for demos/tests while a real game is using the default one).
    static const char* gyro_path = [] {
        const char* env = getenv("MANGOHUD_HORIZON_FILE");
        return (env && *env) ? env : "/tmp/mangohud_custom";
    }();
    // When the data last arrived; nothing is drawn if it's stale or missing
    // (e.g. the gyro script isn't running).
    static auto last_data_time = std::chrono::steady_clock::time_point{};
    FILE* gyro_file = fopen(gyro_path, "r");
    if (gyro_file) {
        char buffer[256];
        if (fgets(buffer, sizeof(buffer), gyro_file)) {
            last_data_time = std::chrono::steady_clock::now();
            float v1, v2, v3;
            const char* ux = strstr(buffer, "UX:");
            const char* uy = strstr(buffer, "UY:");
            const char* uz = strstr(buffer, "UZ:");
            const char* p = strstr(buffer, "P:");
            const char* r = strstr(buffer, "R:");
            if (ux && uy && uz && sscanf(ux, "UX:%f", &v1) == 1 &&
                sscanf(uy, "UY:%f", &v2) == 1 && sscanf(uz, "UZ:%f", &v3) == 1) {
                target_up[0] = v1; target_up[1] = v2; target_up[2] = v3;
            } else if (p && r && sscanf(p, "P:%f", &v1) == 1 && sscanf(r, "R:%f", &v2) == 1) {
                // Older data without UX/UY/UZ: build "up" from pitch/roll.
                float pr = v1 * 3.14159265f / 180.0f, rr = v2 * 3.14159265f / 180.0f;
                target_up[0] = sinf(rr) * cosf(pr);
                target_up[1] = cosf(rr) * cosf(pr);
                target_up[2] = -sinf(pr);
            }
            const char* y = strstr(buffer, "YAW:");
            if (y && sscanf(y, "YAW:%f", &v1) == 1) {
                if (!have_yaw)
                    yaw = v1;  // start where the data starts, no spin-up
                target_yaw = v1;
                have_yaw = true;
            }
            const char* lf = strstr(buffer, "LF:");
            if (lf && sscanf(lf, "LF:%f", &v1) == 1)
                target_forward = v1;
            const char* lx = strstr(buffer, "LX:");
            if (lx && sscanf(lx, "LX:%f", &v1) == 1)
                target_lateral = v1;
        }
        fclose(gyro_file);
    }

    auto time_now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(time_now - last_time).count();
    last_time = time_now;
    if (dt > 0.25f)
        dt = 0.25f;
    // "up" is used as-is here; roll and yaw get smoothed further down.
    for (int i = 0; i < 3; i++)
        up[i] = target_up[i];
    float accel_k = 1.0f - expf(-accel_smoothing_speed * dt);
    forward += (target_forward - forward) * accel_k;
    lateral += (target_lateral - lateral) * accel_k;
    yaw = target_yaw;

    // How strong is the push right now? The bigger of: acceleration, or
    // how fast the acceleration is changing - each scaled so 1.0 = "full".
    // This uses its own filtered copy of the acceleration only to decide
    // dot SIZE (otherwise sensor noise would make the dots flicker); the
    // scene's position uses the raw values above.
    {
        static float size_forward = 0.0f, size_lateral = 0.0f;
        static float prev_forward = 0.0f, prev_lateral = 0.0f;
        static float jerk_gps = 0.0f;  // filtered change in acceleration, g/s
        float k = 1.0f - expf(-10.0f * dt);
        size_forward += (forward - size_forward) * k;
        size_lateral += (lateral - size_lateral) * k;
        float side = size_includes_sideways ? size_lateral : 0.0f;
        float accel_g = sqrtf(size_forward * size_forward + side * side);
        if (dt > 0.0f) {
            float dfwd = size_forward - prev_forward;
            float dlat = size_includes_sideways ? size_lateral - prev_lateral : 0.0f;
            float jerk_now = sqrtf(dfwd * dfwd + dlat * dlat) / dt;
            jerk_gps += (jerk_now - jerk_gps) * (1.0f - expf(-8.0f * dt));
        }
        prev_forward = size_forward;
        prev_lateral = size_lateral;
        auto scaled = [](float v, float dead, float full) {
            return std::max(0.0f, std::min(1.0f, (v - dead) / (full - dead)));
        };
        float target_motion = std::max(
            scaled(accel_g, motion_deadzone_g, motion_full_accel_g),
            scaled(jerk_gps, motion_deadzone_jerk_gps, motion_full_jerk_gps));
        // Grow quickly, shrink back a bit more gently.
        float speed = target_motion > motion_level ? motion_rise_speed : motion_fall_speed;
        motion_level += (target_motion - motion_level) * (1.0f - expf(-speed * dt));
    }

    if (time_now - last_data_time > std::chrono::seconds(1))
        return false;  // no recent gyro data: draw nothing

    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    ImVec2 display = ImGui::GetIO().DisplaySize;
    // MangoHud turns anti-aliasing off globally; switch it back on just
    // for this overlay so the dots and tilted water edge look smooth.
    ImDrawListFlags saved_flags = draw_list->Flags;
    draw_list->Flags |= ImDrawListFlags_AntiAliasedLines | ImDrawListFlags_AntiAliasedFill;
    const float short_side = std::min(display.x, display.y);
    const float focal = short_side * focal_frac;

    // Speeding up pushes the whole scene (water and dots) down, braking
    // pushes it up, like water sloshing in the car.
    float shift;
    if (forward >= 0.0f)  // speeding up: scene moves down
        shift = std::min(display.y * forward_max_frac,
                         forward * display.y * forward_pixels_per_g_frac);
    else                  // braking: scene moves up, more strongly
        shift = std::max(-display.y * brake_max_frac,
                         forward * display.y * brake_pixels_per_g_frac);

    // ---- view onto a fixed, undistorted panorama --------------------
    // The scene is a flat panorama wrapped around you: the horizon is a
    // straight line, rows of dots are straight and evenly spaced, and
    // columns sit at fixed compass directions. The Deck is a window onto
    // it: pitch moves the picture up/down, roll rotates the whole picture,
    // and turning (yaw) slides the WHOLE picture - horizon, water and
    // dots together - straight sideways across the screen, bringing new
    // dots into view. Positions are proportional to angles, so there's
    // no lens distortion - the picture just moves rigidly.
    const float cx = display.x * 0.5f;
    const float cy = display.y * 0.5f + shift;
    // Heading tracked continuously (not wrapped at 360) so the picture
    // never jumps after a full turn.
    static float heading_deg = 0.0f, last_yaw_seen = 0.0f;
    static bool heading_started = false;
    if (have_yaw) {
        if (!heading_started) {
            last_yaw_seen = yaw;
            heading_started = true;
        }
        heading_deg += fmodf(yaw - last_yaw_seen + 540.0f, 360.0f) - 180.0f;
        last_yaw_seen = yaw;
    }
    // Smooth the turn so the sideways slide eases in and out.
    static float heading_smoothed = 0.0f;
    heading_smoothed += (heading_deg - heading_smoothed) * (1.0f - expf(-yaw_smoothing_speed * dt));
    // Turning left (heading up) slides the picture to the right.
    float pan_x = (invert_yaw ? -heading_smoothed : heading_smoothed) * 3.14159265f / 180.0f * focal;
    // Where the picture's centre currently is on screen.
    const float ox = cx + pan_x, oy = cy;
    float u[3] = { up[0], up[1], up[2] };
    if (invert_roll)
        u[0] = -u[0];
    {
        float len = sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (len < 1e-6f) { u[0] = 0; u[1] = 1; u[2] = 0; len = 1; }
        for (float& c : u) c /= len;
    }
    // How far up the Deck is pointing (radians; + = looking up), and the
    // on-screen rotation of the picture (from where "up" points on screen).
    float view_elev = asinf(std::max(-1.0f, std::min(1.0f, -u[2])));
    // Roll angle of the picture, smoothed (wrap-aware).
    static float roll_smoothed = 0.0f;
    {
        float un = sqrtf(u[0] * u[0] + u[1] * u[1]);
        float roll_now = un > 1e-4f ? atan2f(u[0], u[1]) : roll_smoothed;
        float d = remainderf(roll_now - roll_smoothed, 6.2831853f);
        roll_smoothed += d * (1.0f - expf(-roll_smoothing_speed * dt));
    }
    float rot_c = cosf(roll_smoothed);
    float rot_s = sinf(roll_smoothed);
    // Panorama point (pixels, y down, relative to the picture's centre)
    // -> screen position: rotate by roll, then place at the picture's
    // centre (which turning slides sideways). And back again.
    auto to_screen = [&](float px_, float py_) {
        return ImVec2(ox + rot_c * px_ - rot_s * py_, oy + rot_s * px_ + rot_c * py_);
    };
    auto pano_y = [&](ImVec2 q) {  // panorama y of a screen point
        float dx = q.x - ox, dy = q.y - oy;
        return -rot_s * dx + rot_c * dy;
    };
    // The screen centre in panorama coordinates (to know which dots show).
    const float view_px = -rot_c * pan_x;
    const float view_py = rot_s * pan_x;
    // The horizon's y in the panorama: below centre when looking up.
    const float horizon_py = focal * view_elev;

    // ---- water: everything below the horizon --------------------------
    {
        auto depth_of = [&](ImVec2 q) { return pano_y(q) - horizon_py; };  // pixels below the horizon
        ImVec2 rect[4] = { ImVec2(0, 0), ImVec2(display.x, 0),
                           ImVec2(display.x, display.y), ImVec2(0, display.y) };
        float deepest = 0.0f;
        for (int i = 0; i < 4; i++)
            deepest = std::max(deepest, depth_of(rect[i]));
        // Clip the screen rectangle to the part below the horizon.
        ImVec2 clipped[8];
        int n = 0;
        for (int i = 0; i < 4; i++) {
            ImVec2 a = rect[i], b = rect[(i + 1) % 4];
            float da = depth_of(a), db = depth_of(b);
            if (da >= 0)
                clipped[n++] = a;
            if ((da >= 0) != (db >= 0)) {
                float t = da / (da - db);
                clipped[n++] = ImVec2(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
            }
        }
        if (n >= 3 && deepest > 0.0f) {
            // Strongest just under the surface, fading linearly to nothing
            // at the deepest screen corner. No line at the surface.
            ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
            draw_list->PrimReserve((n - 2) * 3, n);
            unsigned base = draw_list->_VtxCurrentIdx;
            for (int i = 0; i < n; i++) {
                float fade = 1.0f - std::max(0.0f, depth_of(clipped[i])) / deepest;
                unsigned a = (unsigned)(((water_color >> IM_COL32_A_SHIFT) & 0xFF) * fade);
                ImU32 col = (water_color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
                draw_list->PrimWriteVtx(clipped[i], uv, col);
            }
            for (int i = 1; i < n - 1; i++) {
                draw_list->PrimWriteIdx((ImDrawIdx)(base));
                draw_list->PrimWriteIdx((ImDrawIdx)(base + i));
                draw_list->PrimWriteIdx((ImDrawIdx)(base + i + 1));
            }
        }
    }

    // ---- dot lattice, fixed in the panorama ---------------------------
    // Straight rows parallel to the horizon, every other row offset by
    // half a column. The horizon row has the biggest dots; each row away
    // is row_shrink times smaller.
    {
        const float col_px = short_side * col_spacing_frac;
        const float row_spacing = short_side * row_spacing_frac;

        const float size_boost = 1.0f + (motion_size_boost - 1.0f) * motion_level;
        const float r0 = short_side * dot_radius_frac * size_boost;
        // Only the rows/columns around the part of the panorama that's on
        // screen, at any rotation.
        float reach = sqrtf(display.x * display.x + display.y * display.y) * 0.5f;
        int col_lo = (int)floorf((view_px - reach) / col_px) - 1;
        int col_hi = (int)ceilf((view_px + reach) / col_px) + 1;
        int row_lo = (int)floorf((view_py - reach - horizon_py) / row_spacing) - 1;
        int row_hi = (int)ceilf((view_py + reach - horizon_py) / row_spacing) + 1;
        for (int row = row_lo; row <= row_hi; row++) {
            float radius = r0 * powf(row_shrink, (float)abs(row));
            if (radius < 0.6f)
                continue;  // too small to see
            float py_ = horizon_py + row * row_spacing;
            float stagger = (row & 1) ? col_px * 0.5f : 0.0f;
            for (int col = col_lo; col <= col_hi; col++) {
                ImVec2 pos = to_screen(col * col_px + stagger, py_);
                if (pos.x < -radius || pos.x > display.x + radius ||
                    pos.y < -radius || pos.y > display.y + radius)
                    continue;
                draw_list->AddCircleFilled(pos, radius, dot_color, 0);
            }
        }
    }

    draw_list->Flags = saved_flags;
    return true;
}
