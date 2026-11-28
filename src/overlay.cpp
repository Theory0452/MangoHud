#include <sstream>
#include <iomanip>
#include <algorithm>
#include <thread>
#include <condition_variable>
#include <spdlog/spdlog.h>
#include <spdlog/cfg/env.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <filesystem.h>
// #include <sys/stat.h>
#include "overlay.h"
#include "cpu.h"
#include "gpu.h"
#include "hud_elements.h"
#include "memory.h"
#include "timing.hpp"
#include "fcat.h"
#include "mesa/util/macros.h"
#include "battery.h"
#include "device.h"
#include "string_utils.h"
#include "file_utils.h"
#include "pci_ids.h"
#include "iostats.h"
#include "amdgpu.h"
#include "fps_metrics.h"
#include "net.h"
#include "fex.h"
#include "ftrace.h"

#ifdef __linux__
#include <libgen.h>
#include <unistd.h>
#endif

namespace fs = ghc::filesystem;
using namespace std;

string gpuString,wineVersion,wineProcess;
uint32_t deviceID;
bool gui_open = false;
bool fcat_open = false;
struct benchmark_stats benchmark;
ImVec2 real_font_size;
std::deque<logData> graph_data;
overlay_params *_params {};
double min_frametime, max_frametime;
bool gpu_metrics_exists = false;
bool steam_focused = false;
vector<float> frametime_data(200,0.f);
int fan_speed;
fcatoverlay fcatstatus;
std::string drm_dev;
int current_preset;

void init_spdlog()
{
   if (spdlog::get("MANGOHUD"))
      return;

   spdlog::set_default_logger(spdlog::stderr_color_mt("MANGOHUD")); // Just to get the name in log
   if (getenv("MANGOHUD_USE_LOGFILE"))
   {
      try
      {
         // Not rotating when opening log as proton/wine create multiple (sub)processes
         auto log = std::make_shared<spdlog::sinks::rotating_file_sink_mt> (get_config_dir() + "/MangoHud/MangoHud.log", 10*1024*1024, 5, false);
         spdlog::get("MANGOHUD")->sinks().push_back(log);
      }
      catch (const spdlog::spdlog_ex &ex)
      {
         SPDLOG_ERROR("{}", ex.what());
      }
   }
#ifdef DEBUG
   spdlog::set_level(spdlog::level::level_enum::debug);
#endif
   spdlog::cfg::load_env_levels();

   // Use MANGOHUD_LOG_LEVEL to correspond to SPDLOG_LEVEL
   if (getenv("MANGOHUD_LOG_LEVEL")) {
      std::string log_level = getenv("MANGOHUD_LOG_LEVEL");
      vector<string> levels;
      levels = {"trace","debug","info","warning","error","critical","off"};
      for (auto & element : levels) {
         transform(log_level.begin(), log_level.end(), log_level.begin(), ::tolower);
         if(log_level == element ) {
            spdlog::set_level(spdlog::level::from_str(log_level));
         }
      }
#ifndef DEBUG
   } else {
      std::string log_level = "info";
      transform(log_level.begin(), log_level.end(), log_level.begin(), ::tolower);
      spdlog::set_level(spdlog::level::from_str(log_level));
#endif
   }

}

void update_hw_info(const struct overlay_params& params, uint32_t vendorID)
{
   auto real_params = get_params();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_fan])
      update_fan();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_stats] || logger->is_active()) {
      cpuStats.UpdateCPUData();

#ifdef __linux__
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_core_load] || real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_mhz] || logger->is_active())
         cpuStats.UpdateCoreMhz();
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_temp] || logger->is_active() || real_params->enabled[OVERLAY_PARAM_ENABLED_graphs])
         cpuStats.UpdateCpuTemp();
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_power] || logger->is_active())
         cpuStats.UpdateCpuPower();
#endif
   }
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats] || logger->is_active()) {
      if (gpus)
         gpus->get_metrics();
   }

#ifdef __linux__
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_battery])
      Battery_Stats.update();
   if (!real_params->device_battery.empty()) {
      device_update(params);
      if (device_found) {
            device_info();
      }
   }
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_ram] || real_params->enabled[OVERLAY_PARAM_ENABLED_swap] || logger->is_active())
      update_meminfo();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_ram_temp])
      update_mem_temp();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_procmem])
      update_procmem();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_io_read] || real_params->enabled[OVERLAY_PARAM_ENABLED_io_write])
      getIoStats(g_io_stats);
#endif
   if (gpus && gpus->active_gpu()) {
      currentLogData.gpu_load = gpus->active_gpu()->metrics.load;
      currentLogData.gpu_temp = gpus->active_gpu()->metrics.temp;
      currentLogData.gpu_core_clock = gpus->active_gpu()->metrics.CoreClock;
      currentLogData.gpu_mem_clock = gpus->active_gpu()->metrics.MemClock;
      currentLogData.gpu_vram_used = gpus->active_gpu()->metrics.sys_vram_used;
      currentLogData.gpu_power = gpus->active_gpu()->metrics.powerUsage;
   }
#ifdef __linux__
   currentLogData.ram_used = memused;
   currentLogData.swap_used = swapused;
   currentLogData.process_rss = proc_mem_resident / float((2 << 29)); // GiB, consistent w/ other mem stats
#endif

   currentLogData.cpu_load = cpuStats.GetCPUDataTotal().percent;
   currentLogData.cpu_temp = cpuStats.GetCPUDataTotal().temp;
   currentLogData.cpu_power = cpuStats.GetCPUDataTotal().power;
   currentLogData.cpu_mhz = cpuStats.GetCPUDataTotal().cpu_mhz;

   // Save data for graphs
   if (graph_data.size() >= kMaxGraphEntries)
      graph_data.pop_front();
   graph_data.push_back(currentLogData);
   if (logger) logger->notify_data_valid();
   HUDElements.update_exec();
}

struct hw_info_updater
{
   bool quit = false;
   std::thread thread {};
   const struct overlay_params* params = nullptr;
   uint32_t vendorID;
   bool update_hw_info_thread = false;

   std::condition_variable cv_hwupdate;
   std::mutex m_cv_hwupdate, m_hw_updating;

   hw_info_updater()
   {
      thread = std::thread(&hw_info_updater::run, this);
      // Anything longer than this wouldn't fit in the 15 byte limit
      pthread_setname_np(thread.native_handle(), "mangohud-hwinfo");
   }

   ~hw_info_updater()
   {
      quit = true;
      cv_hwupdate.notify_all();
      if (thread.joinable())
         thread.join();
   }

   void update(const struct overlay_params* params_, uint32_t vendorID_)
   {
      std::unique_lock<std::mutex> lk_hw_updating(m_hw_updating, std::try_to_lock);
      if (lk_hw_updating.owns_lock())
      {
         params = params_;
         vendorID = vendorID_;
         update_hw_info_thread = true;
         cv_hwupdate.notify_all();
      }
   }

   void run(){
      while (!quit){
         std::unique_lock<std::mutex> lk_cv_hwupdate(m_cv_hwupdate);
         cv_hwupdate.wait(lk_cv_hwupdate, [&]{ return update_hw_info_thread || quit; });
         if (quit) break;

         if (params)
         {
            std::unique_lock<std::mutex> lk_hw_updating(m_hw_updating);
            update_hw_info(*params, vendorID);
         }
         update_hw_info_thread = false;
      }
   }
};

static std::unique_ptr<hw_info_updater> hw_update_thread;

void stop_hw_updater()
{
   if (hw_update_thread)
      hw_update_thread.reset();
}

void update_hud_info_with_frametime(struct swapchain_stats& sw_stats, const struct overlay_params& params, uint32_t vendorID, uint64_t frametime_ns){
   auto real_params = get_params();
   uint32_t f_idx = sw_stats.n_frames % ARRAY_SIZE(sw_stats.frames_stats);
   uint64_t now = os_time_get_nano(); /* ns */
   auto elapsed = now - sw_stats.last_fps_update; /* ns */
   float frametime_ms = frametime_ns / 1000000.f;

   if (sw_stats.last_present_time) {
        sw_stats.frames_stats[f_idx].stats[OVERLAY_PLOTS_frame_timing] =
            frametime_ns;
      frametime_data.push_back(frametime_ms);
      frametime_data.erase(frametime_data.begin());
   }
#ifdef __linux__
   if (gpus)
      gpus->update_throttling();
#endif
#ifdef HAVE_FEX
   fex::update_fex_stats();
#endif
#ifdef HAVE_FTRACE
   if (real_params->ftrace.enabled) {
      if (!FTrace::object)
         FTrace::object = std::make_unique<FTrace::FTrace>(real_params->ftrace);
      FTrace::object->update();
   }
#endif
   frametime = frametime_ms;
   fps = double(1000 / frametime_ms);
   if (fpsmetrics) fpsmetrics->update(frametime_ms);

   if (elapsed >= real_params->fps_sampling_period) {
      if (!hw_update_thread)
         hw_update_thread = std::make_unique<hw_info_updater>();
      hw_update_thread->update(&params, vendorID);

      if (fpsmetrics) fpsmetrics->update_thread();
#ifdef __linux__
      if (HUDElements.net) HUDElements.net->update();
#endif

      sw_stats.fps = 1000000000.0 * sw_stats.n_frames_since_update / elapsed;

      if (real_params->enabled[OVERLAY_PARAM_ENABLED_time]) {
         std::time_t t = std::time(nullptr);
         std::stringstream time;
         time << std::put_time(std::localtime(&t), real_params->time_format.c_str());
         sw_stats.time = time.str();
      }

      if (real_params->autostart_log && logger && !logger->autostart_init) {
         if ((std::chrono::steady_clock::now() - HUDElements.overlay_start) > std::chrono::seconds(real_params->autostart_log)){
            logger->start_logging();
            logger->autostart_init = true;
         }
      }

      sw_stats.n_frames_since_update = 0;
      sw_stats.last_fps_update = now;

   }
   auto min = std::min_element(frametime_data.begin(), frametime_data.end());
   auto max = std::max_element(frametime_data.begin(), frametime_data.end());
   min_frametime = min[0];
   max_frametime = max[0];
   // double min_time = UINT64_MAX, max_time = 0;
   // for (auto& stat : sw_stats.frames_stats ){
   //    min_time = MIN2(stat.stats[0], min_time);
   //    max_time = MAX2(stat.stats[0], min_time);
   // }
   // min_frametime = min_time / sw_stats.time_dividor;
   // max_frametime = max_time / sw_stats.time_dividor;
   if (real_params->log_interval == 0){
      logger->try_log();
   }

   sw_stats.last_present_time = now;
   sw_stats.n_frames++;
   sw_stats.n_frames_since_update++;
}

void update_hud_info(struct swapchain_stats& sw_stats, const struct overlay_params& params, uint32_t vendorID){
   uint64_t now = os_time_get_nano(); /* ns */
   uint64_t frametime_ns = now - sw_stats.last_present_time;
   if (!get_params()->no_display || logger->is_active())
      update_hud_info_with_frametime(sw_stats, params, vendorID, frametime_ns);
}

float get_time_stat(void *_data, int _idx)
{
   struct swapchain_stats *data = (struct swapchain_stats *) _data;
   if ((ARRAY_SIZE(data->frames_stats) - _idx) > data->n_frames)
      return 0.0f;
   int idx = ARRAY_SIZE(data->frames_stats) +
      data->n_frames < ARRAY_SIZE(data->frames_stats) ?
      _idx - data->n_frames :
      _idx + data->n_frames;
   idx %= ARRAY_SIZE(data->frames_stats);
   /* Time stats are in us. */
   return data->frames_stats[idx].stats[data->stat_selector] / data->time_dividor;
}

void overlay_new_frame(const struct overlay_params& params)
{
   ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
   ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8,-3));
   ImGui::PushStyleVar(ImGuiStyleVar_Alpha, params.alpha);
   if (!params.enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5,5));
   }
   else {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
   }
}

void overlay_end_frame()
{
   ImGui::PopStyleVar(4);
}

void position_layer(struct swapchain_stats& data, const struct overlay_params& params, const ImVec2& window_size)
{
   auto real_params = get_params();
   unsigned width = ImGui::GetIO().DisplaySize.x;
   unsigned height = ImGui::GetIO().DisplaySize.y;
   float margin = 10.0f;
   if (real_params->offset_x > 0 || real_params->offset_y > 0 || real_params->enabled[OVERLAY_PARAM_ENABLED_hud_no_margin])
      margin = 0.0f;

   ImGui::SetNextWindowBgAlpha(real_params->background_alpha);
   ImGui::SetNextWindowSize(window_size, ImGuiCond_Always);
   switch (real_params->position) {
   case LAYER_POSITION_TOP_LEFT:
      data.main_window_pos = ImVec2(margin + real_params->offset_x, margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_TOP_RIGHT:
      data.main_window_pos = ImVec2(width - window_size.x - margin + real_params->offset_x, margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_MIDDLE_LEFT:
      data.main_window_pos = ImVec2(margin + params.offset_x, height / 2 - window_size.y / 2 - margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_MIDDLE_RIGHT:
      data.main_window_pos = ImVec2(width - window_size.x - margin + real_params->offset_x, height / 2 - window_size.y / 2 - margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_BOTTOM_LEFT:
      data.main_window_pos = ImVec2(margin +real_params->offset_x, height - window_size.y - margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_BOTTOM_RIGHT:
      data.main_window_pos = ImVec2(width - window_size.x - margin + real_params->offset_x, height - window_size.y - margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_TOP_CENTER:
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal_stretch]) {
         float content_width = ( real_params->table_columns  * 64);
         data.main_window_pos = ImVec2((width / 2) - (window_size.x / 2) - content_width, margin +  real_params->offset_y);
      }
      else
         data.main_window_pos = ImVec2((width / 2) - (window_size.x / 2), margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_BOTTOM_CENTER:
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal_stretch]) {
         float content_width = (real_params->table_columns  * 64);
         data.main_window_pos = ImVec2((width / 2) - (window_size.x / 2) - content_width,  height - window_size.y - margin + real_params->offset_y);
      }
      else
         data.main_window_pos = ImVec2((width / 2) - (window_size.x / 2), height - window_size.y - margin + real_params->offset_y);
      ImGui::SetNextWindowPos(data.main_window_pos, ImGuiCond_Always);
      break;
   case LAYER_POSITION_COUNT:
      break;
   }
}

void RenderOutlinedText(const char* text, ImU32 textColor) {
   ImGuiWindow* window = ImGui::GetCurrentWindow();
   ImGuiContext& g = *GImGui;
   const ImGuiStyle& style = g.Style;

   float outlineThickness = HUDElements.params->text_outline_thickness;
   ImVec2 textSize = ImGui::CalcTextSize(text);
   ImU32 outlineColor = ImGui::ColorConvertFloat4ToU32(HUDElements.colors.text_outline);
   ImVec2 pos = window->DC.CursorPos;

   ImDrawList* drawList = ImGui::GetWindowDrawList();

   if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_text_outline] && outlineThickness > 0.0f) {
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x - outlineThickness, pos.y), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x + outlineThickness, pos.y), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x, pos.y - outlineThickness), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x, pos.y + outlineThickness), outlineColor, text);
   }

   drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), pos, textColor, text);

   ImGui::ItemSize(textSize, style.FramePadding.y);
}

void right_aligned_text(ImVec4& col, float off_x, const char *fmt, ...)
{
   ImVec2 pos = ImGui::GetCursorPos();
   char buffer[32] {};

   va_list args;
   va_start(args, fmt);
   vsnprintf(buffer, sizeof(buffer), fmt, args);
   va_end(args);

   if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
      ImVec2 sz = ImGui::CalcTextSize(buffer);
      ImGui::SetCursorPosX(pos.x + off_x - sz.x);
   }
   RenderOutlinedText(buffer, ImGui::ColorConvertFloat4ToU32(col));
   // ImGui::TextColored(col,"%s", buffer);
}

void center_text(const std::string& text)
{
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(text.c_str()).x / 2));
}

#ifdef HAVE_DBUS
static float get_ticker_limited_pos(float pos, float tw, float& left_limit, float& right_limit)
{
   //float cw = ImGui::GetContentRegionAvailWidth() * 3; // only table cell worth of width
   float cw = ImGui::GetWindowContentRegionMax().x - ImGui::GetStyle().WindowPadding.x;
   float new_pos_x = ImGui::GetCursorPosX();
   left_limit = cw - tw + new_pos_x;
   right_limit = new_pos_x;

   if (cw < tw) {
      new_pos_x += pos;
      // acts as a delay before it starts scrolling again
      if (new_pos_x < left_limit)
         return left_limit;
      else if (new_pos_x > right_limit)
         return right_limit;
      else
         return new_pos_x;
   }
   return new_pos_x;
}

void render_mpris_metadata(const struct overlay_params& params, mutexed_metadata& meta, uint64_t frame_timing)
{
   static const float overflow = 50.f /* 3333ms * 0.5 / 16.6667 / 2 (to edge and back) */;

   if (meta.meta.valid) {
      auto color = ImGui::ColorConvertU32ToFloat4(params.media_player_color);
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8,0));

      if (!params.enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
         ImGui::Dummy(ImVec2(0.0f, 20.0f));
      }

      if (meta.ticker.needs_recalc) {
         meta.ticker.formatted.clear();
         meta.ticker.longest = 0;
         for (const auto& f : params.media_player_format)
         {
            std::string str;
            try
            {
               str = fmt::format(f,
                                   fmt::arg("artist", meta.meta.artists),
                                   fmt::arg("title", meta.meta.title),
                                   fmt::arg("album", meta.meta.album));
            }
            catch (const fmt::format_error& err)
            {
               SPDLOG_ERROR("formatting error in '{}': {}", f, err.what());
            }
            float w = ImGui::CalcTextSize(str.c_str()).x;
            meta.ticker.longest = std::max(meta.ticker.longest, w);
            meta.ticker.formatted.push_back({str, w});
         }
         meta.ticker.needs_recalc = false;
      }

      float new_pos, left_limit = 0, right_limit = 0;
      get_ticker_limited_pos(meta.ticker.pos, meta.ticker.longest, left_limit, right_limit);

      if (meta.ticker.pos < left_limit - overflow * .5f) {
         meta.ticker.dir = -1;
         meta.ticker.pos = (left_limit - overflow * .5f) + 1.f /* random */;
      } else if (meta.ticker.pos > right_limit + overflow) {
         meta.ticker.dir = 1;
         meta.ticker.pos = (right_limit + overflow) - 1.f /* random */;
      }

      meta.ticker.pos -= .5f * (frame_timing / 16666666.7f /* ns */) * meta.ticker.dir;

      for (const auto& fmt : meta.ticker.formatted)
      {
         if (fmt.text.empty()) continue;
         new_pos = get_ticker_limited_pos(meta.ticker.pos, fmt.width, left_limit, right_limit);
         ImGui::SetCursorPosX(new_pos);
         HUDElements.TextColored(color, "%s", fmt.text.c_str());
      }

      ImGui::PopStyleVar();
   }
}
#endif

static void render_benchmark(swapchain_stats& data, const struct overlay_params& params, const ImVec2& window_size, unsigned height, Clock::time_point now){
   // TODO, FIX LOG_DURATION FOR BENCHMARK
   int benchHeight = (2 + benchmark.percentile_data.size()) * real_font_size.x + 10.0f + 58;
   ImGui::SetNextWindowSize(ImVec2(window_size.x, benchHeight), ImGuiCond_Always);
   if (height - (window_size.y + data.main_window_pos.y + 5) < benchHeight)
      ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y - benchHeight - 5), ImGuiCond_Always);
   else
      ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y + window_size.y + 5), ImGuiCond_Always);
#ifdef MANGOAPP
   ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y + window_size.y + 5), ImGuiCond_Always);
#endif
   float display_time = std::chrono::duration<float>(now - logger->last_log_end()).count();
   static float display_for = 10.0f;
   float alpha;
   if (params.background_alpha != 0){
      if (display_for >= display_time){
         alpha = display_time * params.background_alpha;
         if (alpha >= params.background_alpha){
            ImGui::SetNextWindowBgAlpha(params.background_alpha);
         }else{
            ImGui::SetNextWindowBgAlpha(alpha);
         }
      } else {
         alpha = 6.0 - display_time * params.background_alpha;
         if (alpha >= params.background_alpha){
            ImGui::SetNextWindowBgAlpha(params.background_alpha);
         }else{
            ImGui::SetNextWindowBgAlpha(alpha);
         }
      }
   } else {
      if (display_for >= display_time){
         alpha = display_time * 0.0001;
         ImGui::SetNextWindowBgAlpha(params.background_alpha);
      } else {
         alpha = 6.0 - display_time * 0.0001;
         ImGui::SetNextWindowBgAlpha(params.background_alpha);
      }
   }

   ImGui::Begin("Benchmark", &gui_open, ImGuiWindowFlags_NoDecoration);
   static const char* finished = "Logging Finished";
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(finished).x / 2));
   ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, alpha / params.background_alpha), "%s", finished);
   ImGui::Dummy(ImVec2(0.0f, 8.0f));

   char duration[20];
   snprintf(duration, sizeof(duration), "Duration: %.1fs", std::chrono::duration<float>(logger->last_log_end() - logger->last_log_begin()).count());
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(duration).x / 2));
   ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, alpha / params.background_alpha), "%s", duration);
   for (auto& data_ : benchmark.percentile_data){
      char buffer[20];
      snprintf(buffer, sizeof(buffer), "%s %.1f", data_.first.c_str(), data_.second);
      ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(buffer).x / 2));
      ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, alpha / params.background_alpha), "%s %.1f", data_.first.c_str(), data_.second);
   }

   float max = benchmark.fps_data.empty() ? 0.0f : *max_element(benchmark.fps_data.begin(), benchmark.fps_data.end());
   ImVec4 plotColor = HUDElements.colors.frametime;
   plotColor.w = alpha / params.background_alpha;
   ImGui::PushStyleColor(ImGuiCol_PlotLines, plotColor);
   ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0, 0.0, 0.0, alpha / params.background_alpha));
   ImGui::Dummy(ImVec2(0.0f, 8.0f));
   if (params.enabled[OVERLAY_PARAM_ENABLED_histogram])
      ImGui::PlotHistogram("", benchmark.fps_data.data(), benchmark.fps_data.size(), 0, "", 0.0f, max + 10, ImVec2(ImGui::GetContentRegionAvail().x, 50));
   else
      ImGui::PlotLines("", benchmark.fps_data.data(), benchmark.fps_data.size(), 0, "", 0.0f, max + 10, ImVec2(ImGui::GetContentRegionAvail().x, 50));
   ImGui::PopStyleColor(2);
   ImGui::End();
}

ImVec4 change_on_load_temp(LOAD_DATA& data, unsigned current)
{
   if (current >= data.high_load){
      return data.color_high;
   }
   else if (current >= data.med_load){
      float diff = float(current - data.med_load) / float(data.high_load - data.med_load);
      float x = (data.color_high.x - data.color_med.x) * diff;
      float y = (data.color_high.y - data.color_med.y) * diff;
      float z = (data.color_high.z - data.color_med.z) * diff;
      return ImVec4(data.color_med.x + x, data.color_med.y + y, data.color_med.z + z, HUDElements.params->alpha);
   } else {
      float diff = float(current) / float(data.med_load);
      float x = (data.color_med.x - data.color_low.x) * diff;
      float y = (data.color_med.y - data.color_low.y) * diff;
      float z = (data.color_med.z - data.color_low.z) * diff;
      return ImVec4(data.color_low.x + x, data.color_low.y + y, data.color_low.z + z, HUDElements.params->alpha);
   }
}

void horizontal_separator(struct overlay_params& params) {
    ImGui::SameLine();
    ImGui::Spacing();
    ImGui::SameLine();

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImVec2 cursorPos = ImGui::GetCursorScreenPos();
    ImVec2 startPos(cursorPos.x - 5, cursorPos.y + 2);
    ImVec2 endPos(startPos.x, cursorPos.y + params.font_size * 0.85);

    float outlineThickness = 1.0f;

   if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_text_outline]){
      // Draw the black outline
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, startPos.y), ImVec2(startPos.x - outlineThickness, endPos.y), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x + outlineThickness, startPos.y), ImVec2(startPos.x + outlineThickness, endPos.y), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, startPos.y - outlineThickness/2), ImVec2(startPos.x + outlineThickness, startPos.y - outlineThickness/2), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, endPos.y + outlineThickness/2), ImVec2(startPos.x + outlineThickness, endPos.y + outlineThickness/2), IM_COL32_BLACK, outlineThickness + 2);
   } else {
      outlineThickness *= 2;
   }

    // Draw the separator line
    ImU32 separator_color = ImGui::ColorConvertFloat4ToU32(HUDElements.colors.horizontal_separator);
    drawList->AddLine(startPos, endPos, separator_color, outlineThickness);

    ImGui::SameLine();
    ImGui::Spacing();
}

void render_imgui(swapchain_stats& data, struct overlay_params& params, ImVec2& window_size, bool is_vulkan)
{
   {
      std::unique_lock<std::mutex> lock(config_mtx);
      config_cv.wait(lock, []{ return config_ready; });
   }
   // data.engine = EngineTypes::GAMESCOPE;
   HUDElements.sw_stats = &data;
   auto real_params = get_params();
   if (real_params)
      HUDElements.params = real_params;

   HUDElements.is_vulkan = is_vulkan;
   ImGui::GetIO().FontGlobalScale = real_params->font_scale;
   static float ralign_width = 0, old_scale = 0;
   auto io = ImGui::GetIO();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_fps_only]){
      window_size = ImVec2((to_string(int(HUDElements.sw_stats->fps)).length() * ImGui::CalcTextSize("A").x) + 15.f, get_params()->height);
   } else if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
      window_size = ImVec2(io.DisplaySize.x, real_params->height);
   } else {
      window_size = ImVec2(real_params->width, real_params->height);
   }
   unsigned height = io.DisplaySize.y;
   auto now = Clock::now();

   if (old_scale != real_params->font_scale) {
      HUDElements.ralign_width = ralign_width = ImGui::CalcTextSize("A").x * 4 /* characters */;
      old_scale = real_params->font_scale;
   }
   ImGuiTableFlags table_flags = ImGuiTableFlags_NoClip;
   if(real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
      table_flags = ImGuiTableFlags_NoClip | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX;

   if (!real_params->no_display && !steam_focused && get_params()->table_columns){
      ImGui::Begin("Main", &gui_open, ImGuiWindowFlags_NoDecoration);
      if (ImGui::BeginTable("hud", real_params->table_columns, table_flags )) {
         HUDElements.place = 0;
         for (auto& func : HUDElements.ordered_functions){
            if(!real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && func.name != "exec")
               ImGui::TableNextRow();
            func.run();
            HUDElements.place += 1;
            if(!HUDElements.ordered_functions.empty() && real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && HUDElements.ordered_functions.size() != (size_t)HUDElements.place)
               horizontal_separator(params);
         }

         if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
            if (HUDElements.table_columns_count > 0 && HUDElements.table_columns_count < 65 )
               real_params->table_columns = HUDElements.table_columns_count;
            if(!real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal_stretch]) {
               float content_width = ImGui::GetContentRegionAvail().x - (real_params->table_columns * 64);
               window_size = ImVec2(content_width, real_params->height);
            }
         }
         ImGui::EndTable();
         HUDElements.table_columns_count = 0;
      }

      if(logger->is_active())
         ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(data.main_window_pos.x + window_size.x - 15, data.main_window_pos.y + 15), 10, real_params->engine_color, 20);
      window_size = ImVec2(window_size.x, ImGui::GetCursorPosY() + 11.0f);
      ImGui::End();
      if((now - logger->last_log_end()) < 12s && !logger->is_active())
         render_benchmark(data, params, window_size, height, now);
   }

   if(real_params->enabled[OVERLAY_PARAM_ENABLED_fcat])
     {
       fcatstatus.update(&params);
       auto window_corners = fcatstatus.get_overlay_corners();
       auto p_min=window_corners[0];
       auto p_max=window_corners[1];
       auto window_size= window_corners[2];
       ImGui::SetNextWindowPos(p_min, ImGuiCond_Always);
       ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
       ImGui::SetNextWindowSize(window_size);
       ImGui::Begin("FCAT", &fcat_open, ImGuiWindowFlags_NoDecoration| ImGuiWindowFlags_NoBackground);
       ImGui::GetWindowDrawList()->AddRectFilled(p_min,p_max,fcatstatus.get_next_color(data),0.0);
       ImGui::End();
       ImGui::PopStyleVar();
     }

// Gyroscope Horizon Overlay (KineStop-style, virtual camera)
    //
    // Imagine a camera on the back of the Deck looking into a fixed 3D
    // space: a horizon with a dark teal "water" tint below it, and a lattice
    // of teal dots fixed around you (on a big cylinder). The screen shows
    // what that camera sees, so rolling, pitching or turning the Deck just
    // looks at a different part of the same scene - the dots and the
    // horizon always move together as one picture.
    //
    // Data comes from gyro_to_mangohud.py via /tmp/mangohud_custom:
    //   UX/UY/UZ - "up" in the Deck's frame, relative to the calibrated
    //              holding position (X right, Y up the screen, Z toward you)
    //   YAW      - heading in degrees, 0..360 (turning left increases it)
    //   LF / LX  - forward / sideways acceleration in g
    //   P / R    - pitch / roll in degrees (only used if UX/UY/UZ are missing)
    // Looks (colors, dot sizes, water fade) match KineStop's default theme,
    // measured from a screen recording. Speeding up / braking moves the
    // whole scene down / up and makes the dots swell.
    {
        // ---- look & feel ------------------------------------------------
        // One teal for everything, as in KineStop. Colors are R, G, B, A
        // (0-255); lower A = more see-through.
        const ImU32 dot_color         = IM_COL32(0, 144, 165, 196);
        const ImU32 water_color       = IM_COL32(0, 144, 165, 62);  // at the surface; fades to 0 at the screen bottom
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
        FILE* gyro_file = fopen(gyro_path, "r");
        if (gyro_file) {
            char buffer[256];
            if (fgets(buffer, sizeof(buffer), gyro_file)) {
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
    }

}


void init_cpu_stats(overlay_params& params)
{
#ifdef __linux__
   auto& enabled = params.enabled;
   enabled[OVERLAY_PARAM_ENABLED_cpu_stats] = cpuStats.Init()
                           && enabled[OVERLAY_PARAM_ENABLED_cpu_stats];
   enabled[OVERLAY_PARAM_ENABLED_cpu_temp] = cpuStats.GetCpuFile()
                           && enabled[OVERLAY_PARAM_ENABLED_cpu_temp];
#endif
}

struct pci_bus {
   int domain;
   int bus;
   int slot;
   int func;
};

void init_system_info(){
   #ifdef __linux__
      const char* ld_preload = getenv("LD_PRELOAD");
      if (ld_preload)
         unsetenv("LD_PRELOAD");

      ram =  exec("sed -n 's/^MemTotal: *\\([0-9]*\\).*/\\1/p' /proc/meminfo");
      trim(ram);
      cpu =  exec("sed -n 's/^model name.*: \\(.*\\)/\\1/p' /proc/cpuinfo | sed 's/([^)]*)//g' | tail -n1");
      trim(cpu);
      kernel = exec("uname -r");
      trim(kernel);
      os = exec("sed -n 's/PRETTY_NAME=\\(.*\\)/\\1/p' /etc/os-release");
      os.erase(remove(os.begin(), os.end(), '\"' ), os.end());
      trim(os);
      cpusched = read_line("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");

      const char* mangohud_recursion = getenv("MANGOHUD_RECURSION");
      if (!mangohud_recursion) {
         setenv("MANGOHUD_RECURSION", "1", 1);
         // driver = exec("glxinfo -B | sed -n 's/^OpenGL version.*: \\(.*\\)/\\1/p' | sed 's/([^)]*)//g;s/  / /g'");
         // trim(driver);
         unsetenv("MANGOHUD_RECURSION");
      } else {
         driver = "MangoHud glxinfo recursion detected";
      }

// Get WINE version

      wineProcess = get_exe_path();
      auto n = wineProcess.find_last_of('/');
      string preloader = wineProcess.substr(n + 1);
      if (preloader == "wine-preloader" || preloader == "wine64-preloader") {
         // Check if using Proton
         if (wineProcess.find("/dist/bin/wine") != std::string::npos
            || wineProcess.find("/files/bin/wine") != std::string::npos
            || wineProcess.find("/dist/bin-wow64/wine") != std::string::npos
            || wineProcess.find("/files/bin-wow64/wine") != std::string::npos)
         {
            stringstream ss;
            ss << dirname((char*)wineProcess.c_str()) << "/../../version";
            string protonVersion = ss.str();
            ss.str(""); ss.clear();
            ss << read_line(protonVersion);
            std::getline(ss, wineVersion, ' '); // skip first number string
            std::getline(ss, wineVersion, ' ');
            trim(wineVersion);
            string toReplace = "proton-";
            size_t pos = wineVersion.find(toReplace);
            if (pos != std::string::npos) {
               // If found replace
               wineVersion.replace(pos, toReplace.length(), "Proton ");
            }
            else {
               // If not found insert for non official proton builds
               wineVersion.insert(0, "Proton ");
            }
         }
         else {
            char *dir = dirname((char*)wineProcess.c_str());
            stringstream findVersion;
            if (preloader == "wine-preloader")
               findVersion << "\"" << dir << "/wine\" --version";
            else
               findVersion << "\"" << dir << "/wine64\" --version";
            const char *wine_env = getenv("WINELOADERNOEXEC");
            if (wine_env)
               unsetenv("WINELOADERNOEXEC");
            wineVersion = exec(findVersion.str());
            trim(wineVersion);
            SPDLOG_DEBUG("WINE version: {}", wineVersion);
            if (wine_env)
               setenv("WINELOADERNOEXEC", wine_env, 1);
         }
      }
      else {
           wineVersion = "";
      }

      check_for_vkbasalt_and_gamemode();

      if (ld_preload)
         setenv("LD_PRELOAD", ld_preload, 1);

      SPDLOG_DEBUG("Ram:{}", ram);
      SPDLOG_DEBUG("Cpu:{}", cpu);
      SPDLOG_DEBUG("Kernel:{}", kernel);
      SPDLOG_DEBUG("Os:{}", os);
      SPDLOG_DEBUG("Driver:{}", driver);
      SPDLOG_DEBUG("CPU Scheduler:{}", cpusched);
#endif
}

void check_for_vkbasalt_and_gamemode() {
#ifdef __linux__
   static bool checked = false;
   if (checked)
      return;

   if (lib_loaded("gamemode", HUDElements.g_gamescopePid))
      HUDElements.gamemode_bol = true;

   if (lib_loaded("vkbasalt", HUDElements.g_gamescopePid))
      HUDElements.vkbasalt_bol = true;

   checked = true;
#endif
}

void update_fan(){
   // This just handles steam deck fan for now
   static bool init;
   string hwmon_path;

   if (!init){
      string path = "/sys/class/hwmon/";
      auto dirs = ls(path.c_str(), "hwmon", LS_DIRS);
      for (auto& dir : dirs) {
         string full_path = (path + dir + "/name").c_str();
         if (read_line(full_path).find("steamdeck_hwmon") != string::npos){
            hwmon_path = path + dir + "/fan1_input";
            break;
         }
      }
   }

   if (!hwmon_path.empty())
      fan_speed = stoi(read_line(hwmon_path));
   else
      fan_speed = -1;
}

void next_hud_position(){
   auto params = get_params();
   if (params->position < (overlay_param_position::LAYER_POSITION_COUNT - 1)){
      params->position = static_cast<overlay_param_position>(params->position + 1);
   } else {
      params->position = static_cast<overlay_param_position>(0);
   }
}
