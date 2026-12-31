/*
 * Copyright (C) 2026 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#pragma once

#define ImTextureID ImU64

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstddef>
#include <format>
#include <iterator>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/icons.hpp"
#include "../../utils/mutex.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/settings.hpp"
#include "./performance.hpp"
#include "./scene_split.hpp"

// Game-local overlay in the Falcom Engine+ style. Settings, presets and saving stay in renodx::utils::settings.
namespace ffxi_ui {

// The Graphics sections are assigned in is_active_row. Any other section that does not match a category name is shown
// in the first category.
constexpr const char* CATEGORIES[] = {
    "HDR",
    "Graphics",
    "Info",
    "Performance",
#ifndef NDEBUG
    "Debug",
#endif
};
constexpr size_t GRAPHICS_CATEGORY = 1u;
// These show status instead of settings.
constexpr size_t INFO_CATEGORY = 2u;
constexpr size_t PERFORMANCE_CATEGORY = 3u;

constexpr float SIDEBAR_MIN_WIDTH = 130.f;
constexpr float SIDEBAR_MAX_WIDTH = 200.f;
constexpr float SIDEBAR_ITEM_MIN_HEIGHT = 30.f;
// Right edge of the selection line, from the left edge of the row.
constexpr float SIDEBAR_LINE_END = 4.f;
constexpr float SIDEBAR_TEXT_MIN_GAP = 8.f;
constexpr float HEADER_COMBO_MIN_WIDTH = 60.f;
constexpr float CONTENT_MIN_HEIGHT = 160.f;
constexpr float LABEL_MIN_WIDTH = 120.f;
constexpr float CONTROL_MIN_WIDTH = 150.f;

struct TimingRow {
  ffxi_performance::TimerId id;
  const char* label;
  // Shown below the row that it is a part of.
  bool is_part = false;
};

constexpr TimingRow GPU_TIMING_ROWS[] = {
    {.id = ffxi_performance::TIMER_ANTI_ALIASING, .label = "Anti-Aliasing"},
    {.id = ffxi_performance::TIMER_UPSCALER, .label = "DLAA or FSR", .is_part = true},
    {.id = ffxi_performance::TIMER_MOTION_VECTORS, .label = "Motion Vectors", .is_part = true},
    {.id = ffxi_performance::TIMER_COLOR_CONVERSION, .label = "Color Conversion", .is_part = true},
    {.id = ffxi_performance::TIMER_COPIES_AND_WAITING, .label = "Copies and Waiting", .is_part = true},
};
constexpr TimingRow CPU_TIMING_ROWS[] = {
    {.id = ffxi_performance::TIMER_OBJECT_MOTION, .label = "Object Motion"},
    {.id = ffxi_performance::TIMER_ANTI_ALIASING_FRAME, .label = "Anti-Aliasing Frame"},
    {.id = ffxi_performance::TIMER_SCENE_DRAWS, .label = "Scene Draws"},
    {.id = ffxi_performance::TIMER_SCENE_TEXT, .label = "Scene Text"},
    {.id = ffxi_performance::TIMER_INTERFACE_DRAWS, .label = "Interface Draws"},
};
constexpr std::pair<const char*, std::span<const TimingRow>> TIMING_CARDS[] = {
    {"GPU", GPU_TIMING_ROWS},
    {"CPU", CPU_TIMING_ROWS},
};

constexpr ImVec4 THEME_ACCENT = ImVec4(0.298f, 0.553f, 1.000f, 1.000f);
constexpr ImVec4 THEME_ACCENT_BRIGHT = ImVec4(0.451f, 0.667f, 1.000f, 1.000f);
constexpr ImVec4 THEME_ACCENT_DIM = ImVec4(0.231f, 0.427f, 0.784f, 1.000f);
constexpr ImVec4 THEME_SURFACE = ImVec4(0.106f, 0.118f, 0.141f, 1.000f);
constexpr ImVec4 THEME_CARD = ImVec4(0.133f, 0.149f, 0.180f, 1.000f);
constexpr ImVec4 THEME_FRAME = ImVec4(0.161f, 0.180f, 0.216f, 1.000f);
constexpr ImVec4 THEME_FRAME_HOVER = ImVec4(0.204f, 0.227f, 0.271f, 1.000f);
constexpr ImVec4 THEME_FRAME_ACTIVE = ImVec4(0.239f, 0.267f, 0.318f, 1.000f);
constexpr ImVec4 THEME_BORDER = ImVec4(0.200f, 0.227f, 0.271f, 1.000f);
constexpr ImVec4 THEME_TEXT = ImVec4(0.847f, 0.871f, 0.914f, 1.000f);
constexpr ImVec4 THEME_TEXT_DIM = ImVec4(0.435f, 0.467f, 0.522f, 1.000f);
constexpr ImVec4 THEME_TEXT_SELECTED = ImVec4(1.000f, 1.000f, 1.000f, 1.000f);
constexpr ImVec4 THEME_SELECTED = ImVec4(0.298f, 0.553f, 1.000f, 0.180f);
constexpr ImVec4 THEME_HOVER = ImVec4(1.000f, 1.000f, 1.000f, 0.060f);
constexpr ImVec4 THEME_TRANSPARENT = ImVec4(0.000f, 0.000f, 0.000f, 0.000f);
constexpr ImVec4 THEME_STATUS_GOOD = ImVec4(0.400f, 0.800f, 0.450f, 1.000f);
constexpr ImVec4 THEME_STATUS_WARNING = ImVec4(1.000f, 0.700f, 0.250f, 1.000f);
constexpr ImVec4 THEME_COST_LOW = ImVec4(0.950f, 0.850f, 0.350f, 1.000f);
constexpr ImVec4 THEME_COST_HIGH = ImVec4(0.950f, 0.350f, 0.350f, 1.000f);

struct SettingCost {
  const char* key;
  const char* text;
  ImVec4 color;
};

// Shown next to the setting's label. Each one is for the feature when it is on.
constexpr SettingCost SETTING_COSTS[] = {
    {.key = "DLAA", .text = "Cost: High", .color = THEME_COST_HIGH},
    {.key = "AnisotropicFiltering", .text = "Cost: Low", .color = THEME_COST_LOW},
};

constexpr std::pair<ImGuiCol, ImVec4> THEME_COLORS[] = {
    {ImGuiCol_Text, THEME_TEXT},
    {ImGuiCol_TextDisabled, THEME_TEXT_DIM},
    {ImGuiCol_Border, THEME_BORDER},
    {ImGuiCol_FrameBg, THEME_FRAME},
    {ImGuiCol_FrameBgHovered, THEME_FRAME_HOVER},
    {ImGuiCol_FrameBgActive, THEME_FRAME_ACTIVE},
    {ImGuiCol_Button, THEME_FRAME},
    {ImGuiCol_ButtonHovered, THEME_FRAME_HOVER},
    {ImGuiCol_ButtonActive, THEME_ACCENT_DIM},
    {ImGuiCol_SliderGrab, THEME_ACCENT},
    {ImGuiCol_SliderGrabActive, THEME_ACCENT_BRIGHT},
    {ImGuiCol_Header, THEME_SELECTED},
    {ImGuiCol_HeaderHovered, THEME_HOVER},
    {ImGuiCol_HeaderActive, THEME_SELECTED},
    {ImGuiCol_PopupBg, THEME_CARD},
    {ImGuiCol_Separator, THEME_BORDER},
};

static size_t active_category = 0u;
// True when the process is limited to 2 GB of memory. DllMain sets this once.
static bool is_memory_limited = false;

static void OnRegisterOverlay(reshade::api::effect_runtime* runtime) {
  const auto is_active_row = [](const renodx::utils::settings::Setting* setting) {
    // Settings Mode is drawn in the header.
    if (setting->key == "SettingsMode") return false;
    if (setting->is_visible != nullptr && !setting->is_visible()) return false;

    size_t setting_category = 0u;
    if (setting->section == "Anti-Aliasing" || setting->section == "General") {
      setting_category = GRAPHICS_CATEGORY;
    }
    for (size_t i = 0u; i < std::size(CATEGORIES); ++i) {
      if (setting->section == CATEGORIES[i]) {
        setting_category = i;
      }
    }
    return setting_category == active_category;
  };

  const auto draw_label_combo = [](const char* id, int* value, const std::vector<std::string>& labels) {
    // ImGui expects each item to end with a null, and one more null after the last item.
    std::string items;
    for (const auto& label : labels) {
      items += label;
      items.push_back('\0');
    }
    return ImGui::Combo(id, value, items.c_str());
  };

  // Call right after drawing text. When the controls would overlap that text, they stay on the next line.
  const auto align_right = [](float width) {
    const float right_x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width;
    const float text_end_x = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + ImGui::GetScrollX();
    if (right_x >= text_end_x + ImGui::GetStyle().ItemSpacing.x) {
      ImGui::SameLine(right_x);
    }
  };

  for (const auto& [color_index, color] : THEME_COLORS) {
    ImGui::PushStyleColor(color_index, color);
  }
  ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.f);
  ImGui::PushStyleVar(ImGuiStyleVar_GrabRounding, 4.f);
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 4.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.f);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.f, 8.f));

  const auto& style = ImGui::GetStyle();
  bool any_change = false;

  // Header
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(THEME_ACCENT, "RenoDX");
  ImGui::SameLine();
  ImGui::TextDisabled("Final Fantasy XI");

  auto* mode_setting = renodx::utils::settings::FindSetting("SettingsMode");
  // Fits the longest label and the arrow button.
  const auto get_combo_width = [&style](const std::vector<std::string>& labels) {
    float label_width = 0.f;
    for (const auto& label : labels) {
      label_width = std::max(label_width, ImGui::CalcTextSize(label.c_str()).x);
    }
    return label_width + (style.FramePadding.x * 2.f) + ImGui::GetFrameHeight();
  };
  const float preset_combo_width = get_combo_width(renodx::utils::settings::preset_strings);
  const float mode_combo_width = (mode_setting != nullptr) ? get_combo_width(mode_setting->labels) : 0.f;
  const float header_combos_width = preset_combo_width + mode_combo_width;
  const float header_fixed_width = ImGui::CalcTextSize("Reset All").x
                                   + (style.FramePadding.x * 2.f)
                                   + (style.ItemSpacing.x * 2.f);
  // On a narrow overlay both combos shrink by the same factor, so Reset All stays in view.
  const float header_combo_scale = std::min(
      1.f,
      std::max(ImGui::GetContentRegionAvail().x - header_fixed_width, HEADER_COMBO_MIN_WIDTH * 2.f)
          / header_combos_width);
  align_right(header_fixed_width + (header_combos_width * header_combo_scale));

  ImGui::SetNextItemWidth(preset_combo_width * header_combo_scale);
  if (draw_label_combo(
          "##Preset",
          &renodx::utils::settings::preset_index,
          renodx::utils::settings::preset_strings)) {
    if (renodx::utils::settings::IsPresetOff()) {
      for (const auto& callback : renodx::utils::settings::on_preset_off_callbacks) {
        callback();
      }
    } else {
      renodx::utils::settings::LoadSettings(renodx::utils::settings::GetCurrentPresetName());
    }
  }
  ImGui::SetItemTooltip(
      "Selects the settings preset. Off applies the vanilla look and locks all settings.\n"
      "Graphics settings are shared by all presets and stay in effect.");

  const bool is_preset_off = renodx::utils::settings::IsPresetOff();
  ImGui::BeginDisabled(is_preset_off);
  if (mode_setting != nullptr) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(mode_combo_width * header_combo_scale);
    if (draw_label_combo("##SettingsMode", &mode_setting->value_as_int, mode_setting->labels)) {
      const std::unique_lock lock(renodx::utils::mutex::global_mutex);
      mode_setting->Write();
      any_change = true;
    }
    ImGui::SetItemTooltip("Settings Mode. Intermediate and Advanced show more settings.");
  }
  ImGui::SameLine();
  if (ImGui::Button("Reset All")) {
    renodx::utils::settings::ResetSettings();
    any_change = true;
  }
  ImGui::SetItemTooltip(
      "Reset this preset to its default values for the current output mode, including hidden settings.\n"
      "Output Mode, Peak Brightness and Graphics settings are kept.");
  ImGui::EndDisabled();
  ImGui::Separator();

  const float content_height = std::max(CONTENT_MIN_HEIGHT, ImGui::GetContentRegionAvail().y);

  // Sidebar
  const float sidebar_width = std::clamp(
      ImGui::GetContentRegionAvail().x * 0.35f,
      SIDEBAR_MIN_WIDTH,
      SIDEBAR_MAX_WIDTH);
  ImGui::PushStyleColor(ImGuiCol_ChildBg, THEME_SURFACE);
  ImGui::BeginChild("##FfxiSidebar", ImVec2(sidebar_width, content_height), ImGuiChildFlags_Borders);
  const float sidebar_item_height = std::max(SIDEBAR_ITEM_MIN_HEIGHT, ImGui::GetFrameHeight());
  const float sidebar_text_offset = SIDEBAR_LINE_END + std::max(SIDEBAR_TEXT_MIN_GAP, ImGui::GetFontSize() * 0.5f);
  for (size_t i = 0u; i < std::size(CATEGORIES); ++i) {
    const bool is_selected = (i == active_category);
    ImGui::PushStyleColor(ImGuiCol_Header, is_selected ? THEME_SELECTED : THEME_TRANSPARENT);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, is_selected ? THEME_SELECTED : THEME_HOVER);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, is_selected ? THEME_SELECTED : THEME_HOVER);
    ImGui::PushID(CATEGORIES[i]);
    if (ImGui::Selectable("##Category", is_selected, ImGuiSelectableFlags_None, ImVec2(0.f, sidebar_item_height))) {
      active_category = i;
    }
    ImGui::PopID();
    ImGui::PopStyleColor(3);

    // Selectable cannot indent its label without moving the highlight, so the label is drawn here.
    const ImVec2 item_min = ImGui::GetItemRectMin();
    const ImVec2 item_max = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddText(
        ImVec2(
            item_min.x + sidebar_text_offset,
            (item_min.y + item_max.y - ImGui::GetTextLineHeight()) * 0.5f),
        ImGui::GetColorU32(is_selected ? THEME_TEXT_SELECTED : THEME_TEXT),
        CATEGORIES[i]);

    if (is_selected) {
      ImGui::GetWindowDrawList()->AddRectFilled(
          ImVec2(item_min.x + 1.f, item_min.y + 4.f),
          ImVec2(item_min.x + SIDEBAR_LINE_END, item_max.y - 4.f),
          ImGui::GetColorU32(THEME_ACCENT),
          1.5f);
    }
  }

  const float sidebar_free_height = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeight();
  if (sidebar_free_height > 0.f) {
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + sidebar_free_height);
  }
  if (ImGui::Button("Discord", ImVec2(-FLT_MIN, 0.f))) {
    renodx::utils::platform::LaunchURL("https://discord.com/invite/renodx");
  }
  ImGui::SetItemTooltip("Join the RenoDX Discord.");
  ImGui::EndChild();
  ImGui::PopStyleColor();

  ImGui::SameLine();

  // Content. The category name is the child ID, so each category keeps its own scroll position.
  ImGui::BeginChild(
      CATEGORIES[active_category],
      ImVec2(0.f, content_height),
      ImGuiChildFlags_AlwaysUseWindowPadding);
  const bool is_info_page = (active_category == INFO_CATEGORY);
  const bool is_performance_page = (active_category == PERFORMANCE_CATEGORY);
  const bool is_settings_page = !is_info_page && !is_performance_page;
  ImGui::BeginDisabled(is_preset_off && is_settings_page);

  ImGui::PushFont(nullptr, style.FontSizeBase * 1.2f);
  ImGui::TextColored(THEME_ACCENT, "%s", CATEGORIES[active_category]);
  ImGui::PopFont();
  if (is_settings_page) {
    align_right(ImGui::CalcTextSize("Reset Category").x + (style.FramePadding.x * 2.f));
    if (ImGui::Button("Reset Category")) {
      // Collect the rows first. Resetting Tone Mapper changes which rows are visible.
      std::vector<const renodx::utils::settings::Setting*> rows_to_reset;
      for (const auto* setting : *renodx::utils::settings::settings) {
        if (!setting->can_reset || !is_active_row(setting)) continue;
        rows_to_reset.push_back(setting);
      }
      for (const auto* setting : rows_to_reset) {
        renodx::utils::settings::UpdateSetting(setting->key, setting->default_value);
      }
      any_change = true;
    }
    ImGui::SetItemTooltip("Reset the settings shown in this category.");
  }
  ImGui::Spacing();

  if (is_info_page) {
    const auto draw_status_row = [](const char* label, const ImVec4& color, const char* value, const char* help) {
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(label);
      ImGui::TableSetColumnIndex(1);
      ImGui::PushStyleColor(ImGuiCol_Text, color);
      ImGui::TextWrapped("%s", value);
      ImGui::PopStyleColor();
      if (help != nullptr) {
        ImGui::TextWrapped("%s", help);
      }
    };

    ImGui::PushStyleColor(ImGuiCol_ChildBg, THEME_CARD);
    ImGui::BeginChild(
        "##StatusCard",
        ImVec2(0.f, 0.f),
        ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextColored(THEME_ACCENT, "Status");
    ImGui::Spacing();
    if (ImGui::BeginTable("##StatusRows", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
      ImGui::TableSetupColumn("##Label", ImGuiTableColumnFlags_WidthStretch, 0.40f);
      ImGui::TableSetupColumn("##Value", ImGuiTableColumnFlags_WidthStretch, 0.60f);

      if (is_memory_limited) {
        draw_status_row("4GB Patch", THEME_STATUS_WARNING, "Missing",
                        "Apply NTCore's 4GB Patch to pol.exe and restart the game.");
      } else {
        draw_status_row("4GB Patch", THEME_STATUS_GOOD, "On", nullptr);
      }

      switch (ffxi_split::anti_aliasing_status.load(std::memory_order_relaxed)) {
        case ffxi_split::AntiAliasingStatus::OFF:
          draw_status_row("Anti-Aliasing", THEME_TEXT_DIM, "Off", nullptr);
          break;
        case ffxi_split::AntiAliasingStatus::RESTART_REQUIRED:
          draw_status_row("Anti-Aliasing", THEME_STATUS_WARNING, "Restart Needed",
                          "Restart the game to use anti-aliasing.");
          break;
        case ffxi_split::AntiAliasingStatus::HELPER_FAILED:
          draw_status_row("Anti-Aliasing", THEME_STATUS_WARNING, "Helper Stopped",
                          "Set Anti-Aliasing Method to Off and back in Graphics. If this returns, check ReShade.log.");
          break;
        case ffxi_split::AntiAliasingStatus::STARTING:
          draw_status_row("Anti-Aliasing", THEME_TEXT_DIM, "Starting", nullptr);
          break;
        case ffxi_split::AntiAliasingStatus::DLAA_UNAVAILABLE:
          draw_status_row("Anti-Aliasing", THEME_STATUS_WARNING, "Unavailable",
                          "DLAA needs an NVIDIA RTX GPU.");
          break;
        case ffxi_split::AntiAliasingStatus::FSR_3_UNAVAILABLE:
          draw_status_row("Anti-Aliasing", THEME_STATUS_WARNING, "Unavailable",
                          "FSR 3 needs the Microsoft Visual C++ Redistributable (x64).");
          break;
        case ffxi_split::AntiAliasingStatus::FSR_4_UNAVAILABLE:
          draw_status_row("Anti-Aliasing", THEME_STATUS_WARNING, "Unavailable",
                          "FSR 4 needs a supported GPU, such as a Radeon RX 6000 or newer.");
          break;
        case ffxi_split::AntiAliasingStatus::WAITING:
          draw_status_row("Anti-Aliasing", THEME_TEXT_DIM, "Waiting for 3D Scene",
                          "If this stays during play, check ReShade.log.");
          break;
        case ffxi_split::AntiAliasingStatus::ACTIVE:
          draw_status_row("Anti-Aliasing", THEME_STATUS_GOOD, "Active", nullptr);
          break;
      }
      ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, THEME_CARD);
    ImGui::BeginChild(
        "##CreditsCard",
        ImVec2(0.f, 0.f),
        ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextColored(THEME_ACCENT, "Credits");
    ImGui::Spacing();
    ImGui::TextWrapped("DLAA uses NVIDIA DLSS. This mod is not affiliated with or endorsed by NVIDIA.");
    ImGui::TextWrapped("FSR 3 and FSR 4 use the AMD FSR SDK. This mod is not affiliated with or endorsed by AMD.");
    ImGui::TextWrapped("dgVoodoo2 by Dege: github.com/dege-diosg/dgVoodoo2");
    ImGui::TextWrapped("Luma Framework by Filippo Tarpini and contributors, including Hlib Omelchenko: reference for DLSS in 32-bit games and motion vectors.");
    ImGui::EndChild();
    ImGui::PopStyleColor();
  }

  if (is_performance_page) {
    std::array<ffxi_performance::Timer, ffxi_performance::TIMER_COUNT> timers;
    {
      const std::unique_lock lock(ffxi_split::split_state.mutex);
      ffxi_split::split_state.performance.is_drawn = true;
      timers = ffxi_split::split_state.performance.shown;
    }
    const auto& frame_timer = timers[ffxi_performance::TIMER_FRAME];
    if (frame_timer.count == 0u) {
      ImGui::TextDisabled("Measuring...");
    } else {
      const double frame_ms = frame_timer.GetAverage();
      const bool is_anti_aliasing_off = (ffxi_split::anti_aliasing_status.load(std::memory_order_relaxed)
                                         == ffxi_split::AntiAliasingStatus::OFF);
      ImGui::PushStyleColor(ImGuiCol_ChildBg, THEME_CARD);
      ImGui::PushStyleColor(ImGuiCol_PlotHistogram, THEME_ACCENT_DIM);
      ImGui::BeginChild(
          "##FrameCard",
          ImVec2(0.f, 0.f),
          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
      ImGui::TextColored(THEME_ACCENT, "Frame");
      ImGui::Spacing();
      ImGui::TextWrapped("%.2f ms (%.0f FPS), max %.2f ms", frame_ms, 1000. / frame_ms, frame_timer.max_ms);
      ImGui::EndChild();
      ImGui::Dummy(ImVec2(0.f, 2.f));

      for (const auto& [title, rows] : TIMING_CARDS) {
        ImGui::BeginChild(
            title,
            ImVec2(0.f, 0.f),
            ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextColored(THEME_ACCENT, "%s", title);
        ImGui::Spacing();
        if (ImGui::BeginTable("##Timings", 4, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
          ImGui::TableSetupColumn("##Label", ImGuiTableColumnFlags_WidthStretch, 0.40f);
          ImGui::TableSetupColumn("##Average", ImGuiTableColumnFlags_WidthStretch, 0.17f);
          ImGui::TableSetupColumn("##Max", ImGuiTableColumnFlags_WidthStretch, 0.17f);
          ImGui::TableSetupColumn("##Share", ImGuiTableColumnFlags_WidthStretch, 0.26f);
          ImGui::TableNextRow();
          ImGui::TableSetColumnIndex(1);
          ImGui::TextDisabled("Avg ms");
          ImGui::TableSetColumnIndex(2);
          ImGui::TextDisabled("Max ms");
          ImGui::TableSetColumnIndex(3);
          ImGui::TextDisabled("Frame Share");
          for (const auto& row : rows) {
            const auto& timer = timers[row.id];
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            const float indent = (row.is_part ? ImGui::GetFontSize() : 0.f);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + indent);
            ImGui::TextUnformatted(row.label);
            ImGui::TableSetColumnIndex(1);
            if (timer.count == 0u) {
              ImGui::TextDisabled("%s", is_anti_aliasing_off ? "Off" : "N/A");
              continue;
            }
            const double average_ms = timer.GetAverage();
            ImGui::Text("%.3f", average_ms);
            ImGui::TableSetColumnIndex(2);
            if (row.id == ffxi_performance::TIMER_COPIES_AND_WAITING) {
              ImGui::TextDisabled("-");
            } else {
              ImGui::Text("%.3f", timer.max_ms);
            }
            ImGui::TableSetColumnIndex(3);
            const auto share = static_cast<float>(average_ms / frame_ms);
            ImGui::ProgressBar(std::min(share, 1.f), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight()),
                               std::format("{:.1f}%", share * 100.f).c_str());
          }
          ImGui::EndTable();
        }
        ImGui::EndChild();
        ImGui::Dummy(ImVec2(0.f, 2.f));
      }
      ImGui::PopStyleColor(2);
    }
  }

  std::vector<std::string> sections;
  for (const auto* setting : *renodx::utils::settings::settings) {
    if (!is_active_row(setting)) continue;
    if (std::find(sections.begin(), sections.end(), setting->section) != sections.end()) continue;
    sections.push_back(setting->section);
  }

  for (const auto& section : sections) {
    ImGui::PushID(section.c_str());
    ImGui::PushStyleColor(ImGuiCol_ChildBg, THEME_CARD);
    ImGui::BeginChild(
        "##Card",
        ImVec2(0.f, 0.f),
        ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextColored(THEME_ACCENT, "%s", section.c_str());
    ImGui::Spacing();

    const float available_width = ImGui::GetContentRegionAvail().x;

    const float reset_width = ImGui::GetFrameHeight() + 4.f;
    float label_width = std::clamp(available_width * 0.46f, 170.f, 360.f);
    if (available_width - label_width - reset_width < CONTROL_MIN_WIDTH) {
      label_width = std::max(LABEL_MIN_WIDTH, available_width - reset_width - CONTROL_MIN_WIDTH);
    }

    if (ImGui::BeginTable("##Rows", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoPadOuterX)) {
      ImGui::TableSetupColumn("##Label", ImGuiTableColumnFlags_WidthFixed, label_width);
      ImGui::TableSetupColumn("##Control", ImGuiTableColumnFlags_WidthStretch);
      ImGui::TableSetupColumn("##Reset", ImGuiTableColumnFlags_WidthFixed, reset_width);

      for (auto* setting : *renodx::utils::settings::settings) {
        if (setting->section != section || !is_active_row(setting)) continue;

        bool changed = false;
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(setting->label.c_str());
        for (const auto& cost : SETTING_COSTS) {
          if (setting->key != cost.key) continue;
          const float cost_end_x = ImGui::GetItemRectSize().x + style.ItemSpacing.x + ImGui::CalcTextSize(cost.text).x;
          // In a narrow column the cost goes below the label.
          if (cost_end_x <= ImGui::GetContentRegionAvail().x) {
            ImGui::SameLine();
          }
          ImGui::TextColored(cost.color, "%s", cost.text);
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::PushID(setting->key.c_str());
        ImGui::BeginDisabled(setting->is_enabled != nullptr && !setting->is_enabled());
        ImGui::SetNextItemWidth(-FLT_MIN);
        switch (setting->value_type) {
          case renodx::utils::settings::SettingValueType::FLOAT:
            changed = ImGui::SliderFloat(
                "##Value",
                &setting->value,
                setting->min,
                setting->max,
                setting->format.c_str());
            break;
          case renodx::utils::settings::SettingValueType::INTEGER:
            changed = draw_label_combo("##Value", &setting->value_as_int, setting->labels);
            break;
          case renodx::utils::settings::SettingValueType::BOOLEAN: {
            const bool is_on = (setting->value_as_int != 0);
            ImGui::PushStyleColor(ImGuiCol_Button, is_on ? THEME_ACCENT : THEME_FRAME);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, is_on ? THEME_ACCENT_BRIGHT : THEME_FRAME_HOVER);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, is_on ? THEME_ACCENT_DIM : THEME_FRAME_ACTIVE);
            // The ### suffix keeps the same ID when the text changes.
            if (ImGui::Button(is_on ? "On###Value" : "Off###Value", ImVec2(ImGui::GetFrameHeight() * 2.4f, 0.f))) {
              setting->value_as_int = (is_on ? 0 : 1);
              changed = true;
            }
            ImGui::PopStyleColor(3);
            break;
          }
          case renodx::utils::settings::SettingValueType::LABEL:
            ImGui::AlignTextToFramePadding();
            ImGui::PushStyleColor(ImGuiCol_Text, THEME_ACCENT_BRIGHT);
            ImGui::TextWrapped("%s", setting->labels[0].c_str());
            ImGui::PopStyleColor();
            break;
          default:
            // No-op: FFXI has no other setting types.
            break;
        }
        if (!setting->tooltip.empty()) {
          ImGui::SetItemTooltip("%s", setting->tooltip.c_str());
        }

        ImGui::TableSetColumnIndex(2);
        if (setting->can_reset) {
          const bool is_using_default = setting->IsUsingDefault();
          ImGui::BeginDisabled(is_using_default);
          if (is_using_default) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(ImColor::HSV(0.f, 0.f, 0.6f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(ImColor::HSV(0.f, 0.f, 0.7f)));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(ImColor::HSV(0.f, 0.f, 0.8f)));
          }

          const float row_font_size = ImGui::GetFontSize();
          ImGui::PushFont(nullptr, style.FontSizeBase * 0.75f);
          const float button_font_size = ImGui::GetFontSize();
          ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, button_font_size * 2.f);
          ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ((row_font_size - button_font_size) * 0.5f));

          const float button_size = ImGui::GetFrameHeight();
          if (ImGui::Button(
                  renodx::utils::icons::View(renodx::utils::icons::UNDO),
                  ImVec2(button_size, button_size))) {
            setting->Set(setting->default_value);
            changed = true;
          }

          ImGui::PopStyleVar();
          ImGui::PopFont();
          if (is_using_default) {
            ImGui::PopStyleColor(3);
          }
          ImGui::EndDisabled();
        }
        ImGui::EndDisabled();
        ImGui::PopID();

        if (changed) {
          const std::unique_lock lock(renodx::utils::mutex::global_mutex);
          setting->Write();
          any_change = true;
        }
      }
      ImGui::EndTable();
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0.f, 2.f));
  }

  ImGui::EndDisabled();
  ImGui::EndChild();

  ImGui::PopStyleVar(6);
  ImGui::PopStyleColor(static_cast<int>(std::size(THEME_COLORS)));

  // Preset Off has no config section, so nothing may be saved while it is selected.
  if (any_change && !is_preset_off) {
    renodx::utils::settings::SaveSettings();
    renodx::utils::settings::SaveGlobalSettings();
  }
}

}  // namespace ffxi_ui
