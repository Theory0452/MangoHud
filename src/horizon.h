#pragma once

// Draws the car-sickness horizon overlay (water, horizon and dot grid) onto
// ImGui's foreground draw list for the current frame, using the latest data
// from gyro_to_mangohud.py. Call between ImGui::NewFrame() and
// ImGui::Render(). Draws nothing and returns false if no gyro data has
// arrived in the last second.
bool render_horizon_overlay();
