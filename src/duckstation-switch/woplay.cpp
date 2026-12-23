#include "woplay.h"
#include "effects.h"
#include "util/postprocessing.h"
#include "core/cheats.h"
#include "core/cdrom.h"
#include "util/cd_image.h"
#include "core/core.h"
#include "core/memory_card_image.h"
#include "core/settings.h"
#include "core/system.h"
#include "core/video_presenter.h"
#include "core/video_thread.h"
#include "core/gpu_backend.h"
#include "util/ini_settings_interface.h"
#include "util/vulkan_device.h"
#include "util/vulkan_swap_chain.h"
#include "util/vulkan_loader.h"
#include "util/vulkan_texture.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"
#include "common/string_util.h"
#include "native_game.h"
#include "play_hud.hpp"
#include "vulkan_pause.h"
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <algorithm>
#include "state_slots.h"
#include "util/imgui_manager.h"
#include <atomic>
#include <chrono>
#include <map>
#include <optional>

LOG_CHANNEL(Host);
extern "C" bool SwitchRunning();
extern "C" void woplay_flush_core_logs();

namespace WoPlay {
static bool active;
static std::string active_bios;
static bool missing_bios;
void SetBIOS(std::string name) { active_bios = std::move(name); }
void MissingBIOS() { missing_bios = true; }
void ShowBIOS()
{
  if (active_bios.empty())
    return;
  INFO_LOG("WoPlay BIOS file {}", active_bios);
  const std::string label = fmt::format("{}  ·  BIOS {}", Settings::GetConsoleRegionName(System::GetRegion()), active_bios);
  Host::AddKeyedOSDMessage(missing_bios ? OSDMessageType::Warning : OSDMessageType::Quick, "WoBIOS",
                           missing_bios ? "指定文件已丢失，本次自动选择 " + label : label);
}

static bool requested;
static Action pending;
static unsigned rewind_limit;
static constexpr unsigned rewind_mb = 192;
unsigned RewindLimit() { return rewind_limit; }

using Clock = std::chrono::steady_clock;
static Clock::time_point undo_deadline{}, first_press{};

// The pause sequence belongs to the core thread. Only the acknowledgement crosses threads.
static unsigned pause_id;
static bool quick_requested;
static int quick_slot;
static std::atomic<unsigned> awaiting_frame{0};
void TraceSave(const char* phase)
{
  if (quick_slot)
  {
    INFO_LOG("WoPlay quick cycle-{} {}", quick_slot, phase);
    return;
  }
  INFO_LOG("WoPlay #{} {}", pause_id, phase);
  woplay_flush_core_logs();
}

void GameFrameSubmitted()
{
  if (!awaiting_frame.load(std::memory_order_relaxed))
    return;
  const unsigned id = awaiting_frame.exchange(0, std::memory_order_relaxed);
  INFO_LOG("WoPlay #{} first game frame submitted", id);
  woplay_flush_core_logs();
}

static void ResumeGame()
{
  TraceSave("resume requested");
  awaiting_frame.store(pause_id, std::memory_order_relaxed);
  System::PauseSystem(false);
  wo_game_frame(1);
}
static bool held;
extern "C" int SwitchUndoTriggers();

void PollUndo()
{
  if (undo_deadline == Clock::time_point{})
    return;
  const auto now = Clock::now();
  if (now >= undo_deadline)
  {
    undo_deadline = {};
    return;
  }
  const int keys = SwitchUndoTriggers();
  if (keys & 2)
    first_press = {};
  else if (keys == 1 && !held)
  {
    if (first_press != Clock::time_point{} && now - first_press <= std::chrono::milliseconds(420))
      RequestPause(Action::Undo);
    first_press = now;
  }
  held = (keys & 1) != 0;
}

bool Active() { return active; }
void SetActive(bool enabled) { active = enabled; }
void RequestPause(Action action)
{
  if (requested || !System::IsRunning() || !System::CanPauseSystem(true))
    return;
  if (action == Action::Rewind && !System::GetAvailableRewindSlots())
  {
    Host::AddOSDMessage(OSDMessageType::Quick, "暂无可用的回溯点");
    return;
  }
  pending = action;
  ++pause_id;
  INFO_LOG("WoPlay #{} pause requested ({})", pause_id, static_cast<int>(action));
  woplay_flush_core_logs();
  requested = true;
  System::PauseSystem(true);
  requested = System::IsPaused();
}

bool PauseRequested() { return requested; }

static std::vector<std::string> Bindings(std::string_view value, bool second_pad = false)
{
  static const std::map<std::string_view, std::string_view> keys = {
    {"A","B"},{"B","A"},{"X","Y"},{"Y","X"},{"L","LeftShoulder"},{"R","RightShoulder"},
    {"ZL","+LeftTrigger"},{"ZR","+RightTrigger"},{"Plus","Start"},{"Minus","Back"},
    {"StickL","LeftStick"},{"StickR","RightStick"},{"Up","DPadUp"},{"Down","DPadDown"},
    {"Left","DPadLeft"},{"Right","DPadRight"},{"LStickLeft","-LeftX"},{"LStickRight","+LeftX"},
    {"LStickUp","-LeftY"},{"LStickDown","+LeftY"},{"RStickLeft","-RightX"},{"RStickRight","+RightX"},
    {"RStickUp","-RightY"},{"RStickDown","+RightY"}
  };
  std::vector<std::string> out;
  for (const auto group : StringUtil::SplitString(value, '|'))
  {
    std::string chord;
    for (const auto part : StringUtil::SplitString(group, '+'))
    {
      auto it = keys.find(part);
      if (it == keys.end())
      {
        chord.clear();
        break;
      }
      if (!chord.empty())
        chord += " & ";
      chord += second_pad ? "SDL-1/" : "SDL-0/";
      chord += it->second;
    }
    if (!chord.empty())
      out.push_back(std::move(chord));
  }
  return out;
}

static std::string FirstCardName()
{
  if (FileSystem::FileExists(Path::Combine(wo_save_dir(), "card1.mcd").c_str()))
    return "card1.mcd";

  // Older hosts used ROM-named or shared raw cards. Never write to a combined two-card image.
  const std::string stem(Path::GetFileTitle(wo_storage_rom()));
  for (const auto& name : {stem + ".srm", std::string("save.srm"), stem + ".mcr", stem + ".mcd"})
  {
    const std::string path = Path::Combine(wo_save_dir(), name);
    if (FileSystem::GetPathFileSize(path.c_str()) != MemoryCardImage::DATA_SIZE)
      continue;
    auto file = FileSystem::OpenManagedCFile(path.c_str(), "rb");
    if (file && std::fgetc(file.get()) == 'M' && std::fgetc(file.get()) == 'C')
      return name;
  }
  return "card1.mcd";
}

static void ConfigureDisplay(SettingsInterface& si)
{
  const char* overlay = Settings::BORDER_OVERLAY_SECTION_NAME;
  const char* path = wo_option("overlayPath", "");
  const bool enabled = std::strcmp(wo_option("overlayEnabled", "false"), "true") == 0 && *path;
  si.SetStringValue(overlay, "PresetName", enabled ? "WoPlay" : "");
  si.SetStringValue(overlay, "ImagePath", enabled ? path : "");
  si.SetBoolValue(overlay, "DestinationAlphaBlend", std::strcmp(wo_option("overlayLayer", "above"), "above") == 0);

  const bool custom = std::string_view(wo_option("Display/AspectRatio", "")) == "custom";
  si.SetBoolValue(overlay, "CustomFrameEnabled", custom);
  si.SetStringValue(overlay, "CustomFrame", wo_option("WoPlay/CustomFrame", ""));
}

// Overlay and layout edits do not change emulation, input, shaders or the GPU backend.
static std::vector<std::string> CoreOptions()
{
  std::vector<std::string> values;
  for (u32 i = 0; const char* key = wo_option_key(i++);)
  {
    if (!std::string_view(key).starts_with("overlay") && std::string_view(key) != "WoPlay/CustomFrame")
      values.emplace_back(wo_option(key, ""));
  }
  return values;
}

void Configure(SettingsInterface& si)
{
  si.SetStringValue("GPU", "Renderer", "Vulkan");
  si.SetStringValue("BIOS", "SearchDirectory", wo_system_dir());
  si.SetStringValue("MemoryCards", "Directory", wo_save_dir());
  si.SetStringValue("Folders", "SaveStates", wo_state_dir());
  si.SetStringValue("Folders", "GameSettings", wo_game_settings_dir());
  si.SetStringValue("Folders", "Screenshots", wo_screenshot_dir());
  si.SetStringValue("Folders", "Cheats", wo_cheat_dir());
  si.SetStringValue("Audio", "Backend", "SDL");
  si.SetBoolValue("Main", "SaveStateOnExit", false);
  si.SetBoolValue("Main", "StartPaused", false);
  si.SetBoolValue("Main", "ApplyGameSettings", true);
  si.SetStringValue("MemoryCards", "Card1Type", "Shared");
  si.SetStringValue("MemoryCards", "Card1Path", FirstCardName().c_str());
  const auto enabled = [](const char* key) { return std::string_view(wo_option(key, "false")) == "true"; };
  si.SetStringValue("MemoryCards", "Card2Type", enabled("card2") ? "Shared" : "None");
  si.SetStringValue("MemoryCards", "Card2Path", "card2.mcd");
  si.SetBoolValue("GPU", "EnableTextureCache", enabled("TextureReplacements/EnableTextureReplacements"));
  si.SetStringValue("Folders", "Textures", "sdmc:/WoPlay/system/duckstation/textures");
  const unsigned percent = std::atoi(wo_option("cpu_percent", "100"));
  u32 numerator, denominator;
  Settings::CPUOverclockPercentToFraction(percent, &numerator, &denominator);
  si.SetUIntValue("CPU", "OverclockNumerator", numerator);
  si.SetUIntValue("CPU", "OverclockDenominator", denominator);
  si.SetBoolValue("CPU", "OverclockEnable", percent != 100);
  for (const char* pad : {"Pad1", "Pad2"})
  {
    for (const char* param : {"AnalogDeadzone", "ButtonDeadzone", "AnalogSensitivity"})
    {
      const auto key = fmt::format("pad{}_{}", pad[3], param);
      if (const char* raw = wo_option(key.c_str(), nullptr))
        si.SetFloatValue(pad, param, std::atoi(raw) / 100.0f);
    }
  }
  for (u32 i = 0; const char* key = wo_option_key(i++);)
  {
    const std::string_view path = key;
    const auto slash = path.find('/');
    if (slash == path.npos)
      continue;
    const bool second_pad = path.starts_with("p2_Pad1/");
    const std::string section(second_pad ? "Pad2" : path.substr(0, slash));
    const char* name = key + slash + 1;
    const char* value = wo_option(key, "");
    const std::string_view field(name);
    if (section == "Console" || section == "BIOS")
    {
      if (!System::IsValid())
        si.SetStringValue(section.c_str(), name, value);
    }
    else if (path == "Display/AspectRatio" && std::string_view(value) == "custom")
      si.SetStringValue("Display", name, "Auto (Game Native)");
    else if (section == "Pad1" || section == "Pad2" || section == "Hotkeys")
    {
      if (field == "Type" || field == "ForceAnalogOnReset" || field == "AnalogDPadInDigitalMode" ||
          field == "InvertLeftStick" || field == "InvertRightStick")
        si.SetStringValue(section.c_str(), name, value);
      else
      {
        auto bindings = Bindings(value, second_pad);
        if (path == "Hotkeys/OpenPauseMenu" && bindings.empty())
          bindings = Bindings("ZL+ZR");
        si.SetStringList(section.c_str(), path == "Hotkeys/ToggleMute" ? "AudioMute" : name, bindings);
      }
    }
    else if (section == "Display" || section == "CPU" || section == "GPU" || section == "Audio" ||
             section == "TextureReplacements" || path == "MemoryCards/FastForwardAccess" ||
             section == "Main" || section == "CDROM")
      si.SetStringValue(section.c_str(), name, value);
  }
  if (std::string_view(wo_option("fast_forward_mode", "hold")) == "toggle")
  {
    auto keys = si.GetStringList("Hotkeys", "ToggleFastForward");
    for (auto& chord : si.GetStringList("Hotkeys", "FastForward"))
      if (std::find(keys.begin(), keys.end(), chord) == keys.end())
        keys.push_back(std::move(chord));
    si.SetStringList("Hotkeys", "FastForward", {});
    si.SetStringList("Hotkeys", "ToggleFastForward", keys);
  }
  const std::string_view rate = wo_option("fast_forward_speed", "200");
  const float speed = rate == "unlimited" ? 0.0f : rate == "150" ? 1.5f :
                      rate == "300" ? 3.0f : rate == "400" ? 4.0f : 2.0f;
  si.SetFloatValue("Main", "FastForwardSpeed", speed);
  si.SetIntValue("Audio", "FastForwardVolume", std::clamp(std::atoi(wo_option("fast_forward_volume", "100")), 0, 100));
  rewind_limit = std::clamp(std::atoi(wo_option("rewind_max_frames", "10")), 5, 20);
  const std::string_view rewind = wo_option("rewind_mode", "auto");
  si.SetBoolValue("Main", "RewindEnable", rewind == "on" ||
                  (rewind == "auto" && !si.GetStringList("Hotkeys", "Rewind").empty()));
  si.SetFloatValue("Main", "RewindFrequency", std::clamp(std::atoi(wo_option("rewind_interval_seconds", "2")), 1, 10));
  si.SetUIntValue("Main", "RewindBufferSizeMB", rewind_mb);

  ConfigureDisplay(si);

  const char* chain = PostProcessing::Config::DISPLAY_CHAIN_SECTION_NAME;
  const auto layers = ReadSlangLayers(wo_option("shaderPreset", ""), wo_option("shaderParameters", "{}"));
  const bool use_slang = !layers.empty() && std::strcmp(wo_option("shaderEnabled", "false"), "true") == 0;
  const u32 previous = si.GetUIntValue(chain, "StageCount", 0);
  si.SetBoolValue(chain, "Enabled", use_slang);
  si.SetUIntValue(chain, "StageCount", use_slang ? static_cast<u32>(layers.size()) : 0);
  for (size_t i = 0; i < std::max<size_t>(previous, layers.size()); ++i)
  {
    const auto section = fmt::format("{}/Stage{}", chain, i + 1);
    si.ClearSection(section.c_str());
    if (!use_slang || i >= layers.size())
      continue;
    si.SetStringValue(section.c_str(), "ShaderName", layers[i].path.c_str());
    for (const auto& [key, value] : layers[i].parameters)
      si.SetFloatValue(section.c_str(), key.c_str(), value);
    INFO_LOG("WoPlay Slang layer {}: {} ({} overrides)", i + 1, layers[i].path, layers[i].parameters.size());
  }
  INFO_LOG("WoPlay game '{}' ROM '{}' saves '{}' states '{}'", wo_title(), wo_rom(), wo_save_dir(), wo_state_dir());
}

namespace {
// For a quick save this runs in the video FIFO, behind the current display
// update and before any commands for the next emulated frame.
static Image CapturePreview(bool queued = false)
{
  if (!queued)
    TraceSave("preview begin");
  const auto start = Clock::now();
  Image preview;
  Error error;
  if (!GPUBackend::RenderScreenshotToBuffer(256, 256, false, true, &preview, &error))
    preview.Invalidate();
  else if (preview.GetFormat() != ImageFormat::RGBA8)
    preview = preview.ConvertToRGBA8(&error).value_or(Image{});
  if (!preview.IsValid())
    WARNING_LOG("WoPlay preview unavailable: {}", error.GetDescription());
  VERBOSE_LOG("WoPlay preview took {:.2f} ms", std::chrono::duration<double, std::milli>(Clock::now() - start).count());
  return preview;
}

bool Transfer(StateSlots& slots, WoStateMenu::Group group, int n, bool save, Image* preview = nullptr)
{
  bool ok;
  if (save)
  {
    Image captured;
    if (!preview)
      captured = CapturePreview();
    const auto result = slots.Save(group, n, preview ? *preview : captured);
    if (result == StateSlots::SaveResult::IndexFailed)
    {
      Host::AddKeyedOSDMessage(OSDMessageType::Warning, "WoPlaySlot", "已保存，档位信息更新失败");
      return true;
    }
    ok = result == StateSlots::SaveResult::Saved;
  }
  else
    ok = slots.Load(group, n);
  const char* label = group == WoStateMenu::Manual ? "即时存档" : group == WoStateMenu::Auto ? "自动存档" : "循环存档";
  if (!ok)
  {
    Host::AddKeyedOSDMessage(OSDMessageType::Error, "WoPlaySlot", !n ? "暂无快速存档" :
                             fmt::format("{}失败  ·  {} {}", save ? "保存" : "读取", label, n));
    return false;
  }
  std::string message = fmt::format("{}{}  ·  档位 {}", save ? "已保存" : "已读取", label, n);
  if (!save && HasMultipleDiscs())
  {
    if (const unsigned disc = CurrentDiscNumber())
      message += fmt::format("  ·  光盘 {}", disc);
  }
  if (!save && System::CanUndoLoadState() && std::string_view(wo_option("undo_load_state", "true")) == "true")
  {
    first_press = {};
    held = (SwitchUndoTriggers() & 1) != 0;
    undo_deadline = Clock::now() + std::chrono::seconds(3);
    message += "  ·  3 秒内双击 ZL 撤销";
  }
  if (group != WoStateMenu::Auto || !save)
    Host::AddKeyedOSDMessage(OSDMessageType::Quick, "WoPlaySlot", std::move(message));
  return true;
}

} // namespace

void SelectBootDisc(std::string& path, unsigned& subimage)
{
  if (wo_disc_explicit() || (!wo_disc_path(1) && !StringUtil::EqualNoCase(Path::GetExtension(path), "pbp") &&
                             !StringUtil::EqualNoCase(Path::GetExtension(path), "m3u")))
    return;
  INISettingsInterface info(Path::Combine(wo_state_dir(), "slots.ini"));
  if (!info.Load(nullptr))
    return;
  const auto last = info.GetStringValue("Disc", "Last", "");
  if (!last.empty())
  {
    if (StringUtil::EqualNoCase(Path::GetExtension(path), "m3u") ||
        StringUtil::EqualNoCase(Path::GetExtension(path), "pbp"))
    {
      if (path == last)
        subimage = info.GetUIntValue("Disc", "Index", 0);
    }
    else
      for (unsigned i = 0; const char* candidate = wo_disc_path(i++);)
        if (candidate == last && FileSystem::FileExists(candidate))
          path = candidate;
  }
}

bool HasMultipleDiscs()
{
  const auto* media = CDROM::GetMedia();
  return wo_disc_path(1) || (media && media->GetSubImageCount() > 1);
}

bool SwitchDisc(int direction, bool notify)
{
  for (unsigned i = 0; const char* path = wo_disc_path(i); ++i)
  {
    if (CDROM::GetMediaPath() != path)
      continue;
    const int target = static_cast<int>(i) + direction;
    const char* next = target >= 0 ? wo_disc_path(target) : nullptr;
    if (next && System::InsertMedia(next))
      return true;
    break;
  }
  if (notify)
    Host::AddKeyedOSDMessage(OSDMessageType::Warning, "WoDisc", "没有可用的目标光盘");
  return false;
}

namespace {
// The core and menu use the same index, one at a time, for this game's session.
std::optional<StateSlots> session_slots;

StateSlots& Slots()
{
  if (!session_slots)
  {
    INFO_LOG("WoPlay slot index loading");
    woplay_flush_core_logs();
    session_slots.emplace(wo_state_dir());
    INFO_LOG("WoPlay slot index ready");
    woplay_flush_core_logs();
  }
  return *session_slots;
}

struct Menu final : WoStateMenu
{
  WoPauseFrame frame{};
  std::vector<Point> rewind_points;
  std::string rewind_binding;

  int capacity(Group g) const override { return Slots().capacity(g); }
  Entry entry(Group g, int n) const override { return Slots().entry(g, n); }
  void renameSlot(Group g, int n, const char* title) override { Slots().renameSlot(g, n, title); }
  void expand(Group g) override { Slots().expand(g); }
  void erase(Group g, int n) override { Slots().erase(g, n); }
  bool presented = false;
  bool frame_retired = false;
  bool preview_presented = false;
  VkImageView preview_view = VK_NULL_HANDLE;

  void PrepareLayoutPreview(WoVulkanMenu& menu)
  {
    // The paused display may be a subrect of VRAM. Sample it in place, with
    // the PS1 mask bit forced opaque, until the menu releases its descriptor.
    auto* texture = static_cast<VulkanTexture*>(VideoPresenter::GetDisplayTexture());
    if (!texture || texture->IsMultisampled())
      return;

    const auto& rect = VideoPresenter::GetDisplayTextureRect();
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = texture->GetImage();
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = texture->GetVkFormat();
    view.components.a = VK_COMPONENT_SWIZZLE_ONE;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(menu.device, &view, nullptr, &menu.previewView) != VK_SUCCESS)
    {
      menu.previewView = VK_NULL_HANDLE;
      WARNING_LOG("WoPlay layout preview unavailable");
      return;
    }

    texture->MakeReadyForSampling();
    preview_view = menu.previewView;
    const float width = static_cast<float>(texture->GetWidth());
    const float height = static_cast<float>(texture->GetHeight());
    menu.previewUV[0] = (rect.left + 0.5f) / width;
    menu.previewUV[1] = (rect.top + 0.5f) / height;
    menu.previewUV[2] = (rect.right - 0.5f) / width;
    menu.previewUV[3] = (rect.bottom - 0.5f) / height;
  }

  Cheats::CodeInfoList codes;
  std::vector<WoMenuItem> cheats;
  std::vector<std::string> enabled;

  void ReadCheats()
  {
    const std::string& serial = System::GetGameSerial();
    if (serial.empty())
      return;
    INFO_LOG("WoPlay cheats loading");
    woplay_flush_core_logs();
    codes = Cheats::GetCodeInfoList(serial, System::GetGameHash(), true, true, true);
    auto ini = System::GetGameSettingsInterface(System::GetGameDatabaseEntry(), serial, true);
    enabled = ini->GetStringList("Cheats", "Enable");
    cheats.clear();
    for (size_t i = 0; i < codes.size(); i++)
    {
      const auto& code = codes[i];
      if (!code.hidden)
        cheats.push_back({code.name.c_str(), std::find(enabled.begin(), enabled.end(), code.name) != enabled.end(),
                          static_cast<int>(i), !code.from_database, 0, 0});
    }
    frame.cheats = cheats.data();
    frame.cheatCount = static_cast<unsigned>(cheats.size());
    INFO_LOG("WoPlay cheats ready: {}", cheats.size());
    woplay_flush_core_logs();
  }

  static int AddCheat(void* ptr, const char* name, const char* body)
  {
    auto* menu = static_cast<Menu*>(ptr);
    if (!name || !*name || !body || !*body || std::strpbrk(name, "[]\r\n") ||
        Cheats::FindCodeInInfoList(menu->codes, name))
      return 0;
    Cheats::CodeInfo code;
    code.name = name;
    code.body = body;
    Error error;
    const auto file = Cheats::GetChtFilename(System::GetGameSerial(), System::GetGameHash(), true);
    if (!Cheats::ValidateCodeBody(code, &error) || !Cheats::UpdateCodeInFile(file.c_str(), name, &code, &error))
    {
      ERROR_LOG("GameShark: {}", error.GetDescription());
      return 0;
    }
    menu->ReadCheats();
    return 1;
  }

  static int Import(void* ptr, const char* path)
  {
    const auto bytes = FileSystem::GetPathFileSize(path);
    if (bytes <= 0 || bytes > 2 * 1024 * 1024)
      return 0;
    auto* menu = static_cast<Menu*>(ptr);
    Error error;
    const auto text = FileSystem::ReadFileToString(path, &error);
    Cheats::CodeInfoList imported;
    if (!text || !Cheats::ImportCodesFromString(&imported, *text, Cheats::FileFormat::Unknown, true, &error))
    {
      ERROR_LOG("Importing GameShark codes: {}", error.GetDescription());
      return 0;
    }
    for (const auto& code : imported)
    {
      if (!Cheats::ValidateCodeBody(code, &error) || Cheats::FindCodeInInfoList(menu->codes, code.name))
        return 0;
    }
    const auto file = Cheats::GetChtFilename(System::GetGameSerial(), System::GetGameHash(), true);
    if (imported.empty() || !Cheats::SaveCodesToFile(file.c_str(), imported, &error))
      return 0;
    menu->ReadCheats();
    return 1;
  }

  void Toggle(int index)
  {
    if (index < 0 || static_cast<size_t>(index) >= codes.size())
      return;
    const auto& code = codes[index];
    auto ini = System::GetGameSettingsInterface(System::GetGameDatabaseEntry(), System::GetGameSerial(), true);
    const bool enable = !ini->RemoveFromStringList("Cheats", "Enable", code.name.c_str());
    if (enable)
      ini->AddToStringList("Cheats", "Enable", code.name.c_str());
    ini->SetBoolValue("Cheats", "EnableCheats", true);
    Error error;
    if (!ini->Save(&error))
    {
      ERROR_LOG("Cheat setting: {}", error.GetDescription());
      return;
    }
    System::ReloadSettingsForPath(ini->GetPath());
    Cheats::ReloadCheats(true, true, false, false, true, true);
    if (enable && code.activation == Cheats::CodeActivation::Manual)
      Cheats::ApplyManualCode(code.name);
    INFO_LOG("WoPlay cheat '{}' active codes {}", code.name, Cheats::GetActiveCheatCount());
    ReadCheats();
  }

  std::vector<std::string> disc_labels;
  std::vector<WoMenuItem> discs;
  bool subimages = false;

  void Prepare()
  {
    if (const auto* media = CDROM::GetMedia())
    {
      subimages = media->HasSubImages();
      for (u32 i = 0; subimages ? i < media->GetSubImageCount() : wo_disc_path(i) != nullptr; ++i)
      {
        disc_labels.emplace_back(subimages ? media->GetSubImageTitle(i) : std::string(Path::GetFileName(wo_disc_path(i))));
      }
      for (u32 i = 0; i < disc_labels.size(); ++i)
      {
        const bool active = subimages ? i == media->GetCurrentSubImage() : CDROM::GetMediaPath() == wo_disc_path(i);
        discs.push_back({disc_labels[i].c_str(), active, static_cast<int>(i), 0, 0, 0});
      }
      frame.discs = discs.data();
      frame.discCount = discs.size();
    }
    frame.stateMenu = this;
    slotBytes = static_cast<unsigned>(System::GetRewindSlotSize());
    budgetBytes = rewind_mb * 1024 * 1024;
    direct = pending == Action::Rewind;
    rewind_binding = wo_option("Hotkeys/Rewind", "None");
    binding = rewind_binding.c_str();
    count = System::GetAvailableRewindSlots();
    frame.hasCheats = !System::GetGameSerial().empty();
    frame.cheatContext = this;
    frame.prepareCheats = [](void* owner) { static_cast<Menu*>(owner)->ReadCheats(); };
    frame.addLocalCode = AddCheat;
    frame.importCheats = Import;
  }

  void prepareRewind() override
  {
    // The Vulkan menu already runs on the video thread. Never post to it and wait here.
    DebugAssert(VideoThread::IsOnThread());
    INFO_LOG("WoPlay rewind previews loading: {}", count);
    woplay_flush_core_logs();
    System::FlushRewindScreenshots();
    const double fps = std::max(1.0f, System::GetVideoFrameRate());
    const u32 current = System::GetFrameNumber();
    rewind_points.reserve(count);
    for (u32 i = 0; i < count; ++i)
    {
      const auto& md = System::GetRewindSlotMetadata(i);
      const double age = static_cast<u32>(current - md.frame_number) / fps;
      rewind_points.push_back({age, md.screenshot_width, md.screenshot_height,
                               reinterpret_cast<const uint8_t*>(md.screenshot_data.data())});
    }
    points = rewind_points.data();
    INFO_LOG("WoPlay rewind previews ready: {} at frame {}", count, current);
    woplay_flush_core_logs();
  }

  bool Present(void (*draw)(VkCommandBuffer, void*), void* data)
  {
    DebugAssert(VideoThread::IsOnThread());
    auto& gpu = VulkanDevice::GetInstance();
    auto* swap = gpu.GetMainSwapChain();
    if (!swap)
      return false;

    frame_retired = false;
    const auto begin = gpu.BeginPresent(swap, 0xff000000);
    if (begin != GPUPresentResult::OK)
    {
      WARNING_LOG("WoPlay menu acquire failed ({})", static_cast<int>(begin));
      return false;
    }
    const u64 fence = gpu.GetCurrentFenceCounter();
    draw(gpu.GetCurrentCommandBuffer(), data);
    const auto end = gpu.EndPresent(swap, false, 0);
    if (end != GPUPresentResult::OK)
    {
      WARNING_LOG("WoPlay menu present failed ({})", static_cast<int>(end));
      return false;
    }

    // The menu can replace or free ImGui textures on the very next frame.
    // Retire this submission before it reuses the vertex buffers or descriptors.
    gpu.WaitForFenceCounter(fence);
    if (gpu.GetCompletedFenceCounter() < fence)
      return false;
    frame_retired = true;
    if (!presented)
    {
      INFO_LOG("WoPlay menu first frame completed (fence {})", fence);
      woplay_flush_core_logs();
      presented = true;
    }
    return true;
  }

  bool Setup()
  {
    DebugAssert(VideoThread::IsOnThread());
    if (!g_gpu_device || g_gpu_device->GetRenderAPI() != RenderAPI::Vulkan)
      return false;
    VulkanDevice& gpu = VulkanDevice::GetInstance();
    INFO_LOG("WoPlay menu draining game submissions");
    woplay_flush_core_logs();
    WoPlayHud::hintDone = true;
    VideoThread::GetGPUBackend()->FlushRender();
    auto* swap = static_cast<VulkanSwapChain*>(gpu.GetMainSwapChain());
    if (!swap || !swap->GetWidth() || !swap->GetHeight() || swap->GetImageCount() < 2)
      return false;

    WoVulkanMenu menu{};
    menu.instance = VulkanLoader::GetVulkanInstance();
    menu.physicalDevice = gpu.GetVulkanPhysicalDevice();
    menu.device = gpu.GetVulkanDevice();
    menu.queueFamily = gpu.GetGraphicsQueueFamilyIndex();
    vkGetDeviceQueue(menu.device, menu.queueFamily, 0, &menu.queue);
    menu.imageCount = swap->GetImageCount();
    menu.getProcAddr = vkGetInstanceProcAddr;
    menu.renderer = this;
    menu.colorFormat = VulkanDevice::TEXTURE_FORMAT_MAPPING[static_cast<u8>(swap->GetFormat())];
    if (!gpu.GetOptionalExtensions().vk_khr_dynamic_rendering)
    {
      menu.renderPass = gpu.GetSwapChainRenderPass(swap->GetFormat(), VK_ATTACHMENT_LOAD_OP_CLEAR);
      if (!menu.renderPass)
        return false;
    }
    frame.renderWidth = swap->GetWidth();
    frame.renderHeight = swap->GetHeight();
    menu.wait = [](void* owner) {
      auto& device = VulkanDevice::GetInstance();
      // EndPresent already submitted the last menu draw and its fence retired.
      // Drain external ImGui uploads without submitting another empty frame.
      if (static_cast<Menu*>(owner)->frame_retired)
        device.WaitForSubmittedWork();
      else
        device.WaitForGPUIdle();
    };
    menu.present = [](void* owner, uint32_t, uint32_t, void (*draw)(VkCommandBuffer, void*), void* data) {
      return static_cast<Menu*>(owner)->Present(draw, data);
    };
    PrepareLayoutPreview(menu);
    gpu.WaitForGPUIdle();
    wo_vulkan_menu_setup(&menu);
    INFO_LOG("WoPlay menu game queue idle, initializing {}x{}, {} images, dynamic rendering {}",
             frame.renderWidth, frame.renderHeight, menu.imageCount, !menu.renderPass);
    woplay_flush_core_logs();
    return true;
  }

  void Close()
  {
    DebugAssert(VideoThread::IsOnThread());
    const auto start = Clock::now();
    // Release ImGui descriptors before the borrowed view and clear the SDK's
    // non-owning callbacks before returning the rendering context to the game.
    wo_glass_end();
    if (preview_view)
      vkDestroyImageView(VulkanDevice::GetInstance().GetVulkanDevice(), preview_view, nullptr);
    const WoVulkanMenu empty{};
    wo_vulkan_menu_setup(&empty);
    VideoThread::GetGPUBackend()->RestoreDeviceContext();
    VERBOSE_LOG("WoPlay menu GPU handoff {:.2f} ms", std::chrono::duration<double, std::milli>(Clock::now() - start).count());
  }
};
}

void RequestQuickSave()
{
  if (!requested && System::IsRunning() && System::CanPauseSystem(true))
  {
    quick_requested = true;
    undo_deadline = {};
    INFO_LOG("WoPlay quick save requested at frame {}", System::GetFrameNumber());
  }
}

static void FinishQuickSave(bool notify = true)
{
  const auto result = Slots().FinishSave();
  const int slot = std::exchange(quick_slot, 0);
  INFO_LOG("WoPlay quick cycle-{} finished at frame {}, saved={}", slot, System::GetFrameNumber(),
           result != StateSlots::SaveResult::Failed);
  if (!notify)
    return;
  if (result == StateSlots::SaveResult::Saved)
    Host::AddKeyedOSDMessage(OSDMessageType::Quick, "WoPlaySlot", fmt::format("已保存循环存档  ·  档位 {}", slot));
  else if (result == StateSlots::SaveResult::IndexFailed)
    Host::AddKeyedOSDMessage(OSDMessageType::Warning, "WoPlaySlot", "已保存，档位信息更新失败");
  else
    Host::AddKeyedOSDMessage(OSDMessageType::Error, "WoPlaySlot", "保存循环存档失败");
}

void OnFrameDone()
{
  if (quick_slot)
  {
    if (!Slots().SaveReady())
      return;
    FinishQuickSave();
  }
  if (!std::exchange(quick_requested, false))
    return;

  auto& slots = Slots();
  quick_slot = slots.Pick(WoStateMenu::Cycle, true);
  const u32 frame = System::GetFrameNumber();
  std::promise<Image> image;
  auto pixels = image.get_future();
  if (!slots.BeginSave(WoStateMenu::Cycle, quick_slot, nullptr,
                       [pixels = std::move(pixels)]() mutable { return pixels.get(); }))
  {
    quick_slot = 0;
    Host::AddKeyedOSDMessage(OSDMessageType::Error, "WoPlaySlot", "保存循环存档失败");
    return;
  }
  // Serialization may synchronously read VRAM. Queue the preview after that
  // barrier, while this frame is still the last update in the video FIFO.
  VideoThread::RunOnThread([frame, image = std::move(image)]() mutable {
    Image preview = CapturePreview(true);
    INFO_LOG("WoPlay quick preview frame {} {}x{}", frame, preview.GetWidth(), preview.GetHeight());
    image.set_value(std::move(preview));
  });
}

// Menu and load commands must see the new index, including when the hotkeys
// are pressed in the same input poll. At most one follow-up save is queued.
static void DrainQuickSave()
{
  if (quick_slot)
    FinishQuickSave();
  if (quick_requested)
  {
    OnFrameDone();
    if (quick_slot)
      FinishQuickSave();
  }
}

bool Pause()
{
  requested = false;
  DrainQuickSave();
  wo_game_frame(0);
  undo_deadline = {};
  if (pending == Action::QuickLoad || pending == Action::Undo)
  {
    if (pending == Action::Undo)
    {
      if (System::CanUndoLoadState())
      {
        const unsigned previous = CurrentDiscNumber();
        System::UndoLoadState();
        const unsigned disc = CurrentDiscNumber();
        if (disc && disc != previous)
          Slots().RememberDisc(CDROM::GetMediaPath(), CDROM::GetCurrentSubImage());
        INFO_LOG("WoPlay undo load frame {} disc {} -> {}", System::GetFrameNumber(), previous, disc);
      }
    }
    else
    {
      auto& slots = Slots();
      Transfer(slots, WoStateMenu::Cycle, slots.Pick(WoStateMenu::Cycle, false), false);
    }
    ResumeGame();
    return true;
  }
  INFO_LOG("Opening WoPlay pause menu");
  // Capture the paused game while its render targets are still bound. The exit
  // path must not read the swap chain after destroying the menu's descriptors.
  std::optional<Image> preview;
  if (std::string_view(wo_option("save_on_exit", "true")) == "true")
    preview = CapturePreview();
  const auto previous_options = CoreOptions();
  Menu menu;
  menu.Prepare();
  INFO_LOG("WoPlay menu prepared, submitting to video thread");
  woplay_flush_core_logs();
  auto& frame = menu.frame;
  bool initialized = false;
  for (;;)
  {
    frame.action = WoNone;
    VideoThread::RunOnThreadAndSync([&]() {
      // Keep the handoff, menu draws and teardown in one video FIFO command.
      // Only cheat updates must return briefly to the core thread.
      if (!initialized)
      {
        if (!menu.Setup())
        {
          ERROR_LOG("WoPlay menu Vulkan setup failed");
          frame.action = WoResume;
          return;
        }
        initialized = true;
      }
      while (!frame.action)
      {
        const bool first_preview = frame.requestLayoutPreview && !menu.preview_presented;
        if (first_preview)
        {
          INFO_LOG("WoPlay PS1 layout preview begin");
          woplay_flush_core_logs();
        }
        if (!SwitchRunning())
          frame.action = WoExit;
        else if (!wo_vulkan_menu_frame(&frame))
        {
          ERROR_LOG("WoPlay menu presentation failed");
          frame.action = WoResume;
        }
        else if (first_preview)
        {
          menu.preview_presented = true;
          INFO_LOG("WoPlay PS1 layout preview texture={} presented=1", menu.preview_view ? 1 : 0);
          woplay_flush_core_logs();
        }
      }
      if (frame.action != WoCheat)
      {
        if (frame.action == WoExit || frame.action == WoSave)
        {
          INFO_LOG("WoPlay menu leaving for {} slot {}", frame.action == WoExit ? "exit" : "save", frame.index);
          woplay_flush_core_logs();
        }
        menu.Close();
      }
    });
    INFO_LOG("WoPlay menu action {} index {} changed {}", frame.action, frame.index, frame.changed);
    woplay_flush_core_logs();
    if (frame.action != WoCheat)
      break;
    menu.Toggle(frame.index);
  }
  if (frame.action == WoExit)
  {
    if (std::string_view(wo_option("save_on_exit", "true")) != "true")
    {
      if (menu.discs.size() > 1 && CDROM::HasMedia())
        Slots().RememberDisc(CDROM::GetMediaPath(), CDROM::GetCurrentSubImage());
      return false;
    }
    // Auto-save records the disc and slot with a single slots.ini replacement.

    const int slot = Slots().Pick(WoStateMenu::Auto, true);
    INFO_LOG("WoPlay exit saving auto-{}", slot);
    woplay_flush_core_logs();
    const bool saved = Transfer(Slots(), WoStateMenu::Auto, slot, true, preview ? &*preview : nullptr);
    INFO_LOG("WoPlay exit saved={}", saved);
    woplay_flush_core_logs();
    if (saved || !SwitchRunning())
      return false;
    Host::AddKeyedOSDMessage(OSDMessageType::Error, "WoPlaySlot", "自动存档失败，已返回游戏");
    frame.action = WoResume;
  }
  // The menu reads libnx while the game polls SDL. Consume presses sampled
  // during the menu, keeping releases and device changes in the SDL queue.
  SDL_PumpEvents();
  SDL_FilterEvents([](void*, SDL_Event* event) {
    if (event->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event->type == SDL_EVENT_JOYSTICK_BUTTON_DOWN)
      return false;
    if (event->type == SDL_EVENT_GAMEPAD_AXIS_MOTION && event->gaxis.axis >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER)
      return event->gaxis.value == 0;
    return true;
  }, nullptr);
  // Applying video or rewind settings can invalidate the selected snapshot.
  if (frame.action == WoRewind && static_cast<unsigned>(frame.index) < System::GetAvailableRewindSlots())
  {
    const auto target = System::GetRewindSlotMetadata(frame.index).frame_number;
    System::LoadRewindSlot(frame.index);
    Host::AddKeyedOSDMessage(OSDMessageType::Quick, "WoPlaySlot", "已回溯到所选进度");
    INFO_LOG("WoPlay rewind slot {} target {} restored {}", frame.index, target, System::GetFrameNumber());
  }
  if (frame.changed)
  {
    const bool core_changed = previous_options != CoreOptions();
    const unsigned old_limit = rewind_limit;
    INFO_LOG("WoPlay applying {} settings", core_changed ? "core and display" : "overlay and layout");
    woplay_flush_core_logs();
    if (core_changed && System::IsFastForwardEnabled())
      System::SetFastForwardEnabled(false);
    {
      auto lock = Core::GetSettingsLock();
      auto& si = *Core::GetBaseSettingsLayer();
      if (core_changed)
        Configure(si);
      else
        ConfigureDisplay(si);
    }
    if (core_changed)
    {
      System::ApplySettings(false);
      if (old_limit != rewind_limit && g_settings.rewind_enable)
        System::ClearMemorySaveStates(true, true);
    }
    VideoPresenter::ReloadWoPlayDisplay(core_changed);
    INFO_LOG("WoPlay display ready for resume");
  }
  bool restart = frame.action == WoReset || frame.action == WoRestart;
  if ((frame.action == WoDisc || frame.action == WoDiscRestart) && static_cast<unsigned>(frame.index) < menu.discs.size())
  {
    const std::string path = menu.subimages ? CDROM::GetMediaPath() : wo_disc_path(frame.index);
    const bool ok = System::InsertMedia(path.c_str(), menu.subimages ? frame.index : 0);
    Host::AddKeyedOSDMessage(ok ? OSDMessageType::Quick : OSDMessageType::Error, "DiscInserted",
                             ok ? fmt::format("已切换至光盘 {}", frame.index + 1) : "换碟失败，请检查光盘文件");
    if (ok)
      Slots().RememberDisc(CDROM::GetMediaPath(), CDROM::GetCurrentSubImage());
    restart = ok && frame.action == WoDiscRestart;
    INFO_LOG("WoPlay disc {} inserted={} restart={}", frame.index + 1, ok, restart);
  }
  if (frame.action == WoSave || frame.action == WoLoad)
    Transfer(Slots(), menu.selected, frame.index, frame.action == WoSave, preview ? &*preview : nullptr);
  if (restart)
  {
    INFO_LOG("WoPlay reset begin, paused={} disc={}", System::IsPaused(), CurrentDiscNumber());
    woplay_flush_core_logs();
    System::ResetSystem();
    INFO_LOG("WoPlay reset complete, paused={}", System::IsPaused());
  }
  ResumeGame();
  return true;
}

void ShutdownMenu()
{
  quick_requested = false;
  if (quick_slot)
    FinishQuickSave(false);
  VideoThread::RunOnThreadAndSync([] { wo_glass_shutdown(); });
  session_slots.reset();
}
} // namespace WoPlay

