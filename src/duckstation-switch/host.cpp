// SPDX-FileCopyrightText: 2019-2026 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: CC-BY-NC-ND-4.0

#include "core/achievements.h"
#include "core/bus.h"
#include "core/controller.h"
#include "core/core_private.h"
#include "core/cpu_core.h"
#include "core/fullscreenui.h"
#include "core/fullscreenui_widgets.h"
#include "core/game_list.h"
#include "core/gpu_backend.h"
#include "core/host.h"
#include "core/system.h"
#include "core/system_private.h"
#include "core/video_thread.h"
#include "core/video_thread_private.h"
#include "core/performance_counters.h"
#include "core/video_presenter.h"
#include "util/http_downloader.h"
#include "util/media_capture.h"
#include "util/imgui_manager.h"
#include "util/input_manager_private.h"
#include "util/cd_image.h"
#include "util/gpu_device.h"
#include "util/input_manager.h"
#include "util/translation.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"
#include "common/threading.h"
#include "common/time_helpers.h"
#include "fmt/format.h"
#include <cstdio>
#include <cstring>
#include <ctime>

#include "common/settings_interface.h"
#include <SDL3/SDL.h>
#include <deque>
#include "native_game.h"
#include "woplay.h"
#include <mutex>

LOG_CHANNEL(Host);

extern "C" {
void* SwitchWindow();
bool SwitchMount();
void SwitchUnmount();
bool SwitchRunning();
void SwitchIdle();
bool SwitchInhibitSleep(bool inhibit);
}

namespace {
Threading::ThreadHandle core_thread_handle;
std::mutex core_thread_events_mutex;
std::deque<MoveOnlyFunction<void()>> cpu_thread_events;
bool running = true;
bool ui_started = false;

// A memory-card flush may wait on a previous write while the core thread
// is stopped. Keep file and shader jobs independent of the event pump.
std::mutex jobs_mutex;
std::deque<MoveOnlyFunction<void()>> jobs;
Threading::KernelSemaphore jobs_ready;
bool finishing = false;

void Worker()
{
  for (;;)
  {
    jobs_ready.Wait();
    MoveOnlyFunction<void()> task;
    {
      const std::lock_guard lock(jobs_mutex);
      if (jobs.empty() && finishing)
        return;
      task = std::move(jobs.front());
      jobs.pop_front();
    }
    task();
  }
}


void SaveSettings()
{
  const auto lock = Core::GetSettingsLock();
  Error error;
  if (!Core::SaveBaseSettingsLayer(&error))
    ERROR_LOG("Settings save failed: {}", error.GetDescription());
}
} // namespace

const Threading::ThreadHandle& Host::GetCoreThreadHandle()
{
  return core_thread_handle;
}

bool Host::IsOnCoreThread()
{
  return core_thread_handle.IsCallingThread();
}

void Host::ReportFatalError(std::string_view title, std::string_view message)
{
  ERROR_LOG("ReportFatalError: {}", message);
  abort();
}

void Host::ReportErrorAsync(std::string_view title, std::string_view message)
{
  if (!title.empty() && !message.empty())
    ERROR_LOG("ReportErrorAsync: {}: {}", title, message);
  else if (!message.empty())
    ERROR_LOG("ReportErrorAsync: {}", message);

  RunOnCoreThread([title = std::string(title), message = std::string(message)] {
    if (ui_started)
      VideoThread::RunOnThread([title, message] {
        FullscreenUI::Initialize();
        FullscreenUI::OpenInfoMessageDialog({}, title, message);
      });
  });
}

void Host::ReportStatusMessage(std::string_view message)
{
  INFO_LOG("ReportStatusMessage: {}", message);
}

void Host::ConfirmMessageAsync(std::string_view icon, std::string_view title, std::string_view message,
                               ConfirmMessageAsyncCallback callback, std::string_view yes_text,
                               std::string_view no_text)
{

  RunOnCoreThread([icon = std::string(icon), title = std::string(title), msg = std::string(message),
                   yes = std::string(yes_text), no = std::string(no_text), cb = std::move(callback)]() mutable {
    if (!ui_started)
      return cb(false);
    VideoThread::RunOnThread([icon, title, msg, yes, no, cb = std::move(cb)]() mutable {
      FullscreenUI::Initialize();
      FullscreenUI::OpenConfirmMessageDialog(icon, title, msg, [cb = std::move(cb)](bool answer) mutable {
        Host::RunOnCoreThread([answer, cb = std::move(cb)]() mutable { cb(answer); });
      }, yes.empty() ? "Yes" : yes, no.empty() ? "No" : no);
    });
  });
}

void Host::ReportDebuggerEvent(CPU::DebuggerEvent event, std::string_view message)
{
  ERROR_LOG("ReportDebuggerEvent: {}", message);
}

std::span<const std::pair<const char*, const char*>> Host::GetAvailableLanguageList()
{
  return {};
}

const char* Host::GetLanguageName(std::string_view language_code)
{
  return "";
}

bool Host::ChangeLanguage(const char* new_language)
{
  return false;
}

s32 Host::Internal::GetTranslatedStringImpl(std::string_view context, std::string_view msg,
                                            std::string_view disambiguation, char* tbuf, size_t tbuf_space)
{
  if (msg == "Return to desktop mode, or exit the application." ||
      msg == "Completely exits the application, returning you to your desktop.")
    msg = "Close DuckStation and return to the launcher.";
  else if (msg == "Launch a game from a file, disc, or starts the console without any disc inserted.")
    msg = "Open a game image or start the console BIOS.";
  if (msg.size() > tbuf_space)
    return -1;
  else if (msg.empty())
    return 0;

  std::memcpy(tbuf, msg.data(), msg.size());
  return static_cast<s32>(msg.size());
}

std::string Host::TranslatePluralToString(const char* context, const char* msg, const char* disambiguation, int count)
{
  TinyString count_str = TinyString::from_format("{}", count);

  std::string ret(msg);
  for (;;)
  {
    std::string::size_type pos = ret.find("%n");
    if (pos == std::string::npos)
      break;

    ret.replace(pos, 2, count_str.view());
  }

  return ret;
}

TinyString Host::TranslatePluralToTinyString(const char* context, const char* msg, const char* disambiguation,
                                             int count)
{
  TinyString ret(msg);
  ret.replace("%n", TinyString::from_format("{}", count));
  return ret;
}

SmallString Host::TranslatePluralToSmallString(const char* context, const char* msg, const char* disambiguation,
                                               int count)
{
  SmallString ret(msg);
  ret.replace("%n", TinyString::from_format("{}", count));
  return ret;
}

void Host::OnSettingsReloaded()
{
}

void Host::CommitBaseSettingChanges()
{
  if (!WoPlay::Active())
    RunOnCoreThread(SaveSettings);
}

void Host::OnSystemStarting()
{
}

void Host::OnSystemStarted(const std::string& disc_path, const std::string& game_serial, const std::string& game_name,
                           GameHash game_hash, const std::string& exe_override)
{
  if (WoPlay::Active())
    WoPlay::ShowBIOS();
  INFO_LOG("Disc Path: {}", disc_path);
  INFO_LOG("Game Serial: {}", game_serial);
  INFO_LOG("Game Name: {}", game_name);
}

extern "C" void woplay_flush_core_logs();
extern "C" void SwitchReportHeap();
void Host::OnSystemStopping()
{
  if (WoPlay::Active())
  {
    ui_started = false;
    WoPlay::ShutdownMenu();
    INFO_LOG("WoPlay menu stopped, shutting down GPU");
    woplay_flush_core_logs();
  }
}

void Host::OnSystemDestroyed()
{
  if (WoPlay::Active())
    running = false;
}

void Host::OnSystemPaused()
{
}

void Host::OnSystemResumed()
{
}

void Host::OnSystemAbnormalShutdown(const std::string_view reason)
{
  ERROR_LOG("System stopped: {}", reason);
}

void Host::OnVideoThreadRunIdleChanged(bool is_active)
{
}

bool Host::SetScreensaverInhibit(bool inhibit, Error* error)
{
  if (SwitchInhibitSleep(inhibit))
    return true;
  Error::SetStringView(error, "Could not update the Switch sleep timer.");
  return false;
}

void Host::OnPerformanceCountersUpdated(const GPUBackend* gpu_backend)
{
}

void Host::OnSystemGameChanged(const std::string& disc_path, const std::string& game_serial,
                               const std::string& game_name, GameHash hash, const std::string& exe_override)
{
}

void Host::OnSystemUndoStateAvailabilityChanged(bool available, u64 timestamp)
{
}

void Host::OnMediaCaptureStarted(MediaCaptureMode mode)
{
}

void Host::OnMediaCaptureStopped()
{
}

void Host::OnHTTPDownloaderActiveChanged(bool active)
{
}

void Host::FrameDoneOnVideoThread(GPUBackend*, u32) {}

void Host::RunOnCoreThread(MoveOnlyFunction<void()> function)
{
  std::unique_lock lock(core_thread_events_mutex);
  cpu_thread_events.emplace_back(std::move(function));
}

void Host::PumpMessagesOnCoreThread(u64)
{
  if (WoPlay::Active() && System::IsRunning())
  {
    wo_game_frame(1);
    WoPlay::PollUndo();
  }
  if (running && !SwitchRunning())
  {
    running = false;
    if (System::IsValid())
      System::ShutdownSystem(false);
  }
  std::unique_lock lock(core_thread_events_mutex);

  for (;;)
  {
    if (cpu_thread_events.empty())
      break;

    auto event = std::move(cpu_thread_events.front());
    cpu_thread_events.pop_front();
    lock.unlock();
    event();
    lock.lock();
  }
}

void Host::RunOnUIThread(MoveOnlyFunction<void()> function)
{
  RunOnCoreThread(std::move(function));
}

void Host::QueueAsyncTask(MoveOnlyFunction<void()> function)
{
  {
    const std::lock_guard lock(jobs_mutex);
    jobs.emplace_back(std::move(function));
  }
  jobs_ready.Post();
}

void Host::RequestResizeHostDisplay(s32 width, s32 height)
{
}

void Host::SerializeSettings(SettingsAccessor& intf)
{
}

void Host::OnSettingsResetToDefault(bool host, bool system, bool controller)
{
}

void Host::RequestExitApplication(bool save_state_if_running)
{
  RunOnCoreThread([save_state_if_running] {
    if (System::IsValid())
      System::ShutdownSystem(save_state_if_running);
    running = false;
  });
}

void Host::RequestExitBigPicture()
{
  RequestExitApplication(false);
}

void Host::RequestSystemShutdown(bool allow_confirm, bool save_state, bool check_memcard_busy)
{
  RunOnCoreThread([=] {
    if (!System::IsValid())
      return;
    const bool busy = check_memcard_busy && System::IsSavingMemoryCards();
    if (busy || allow_confirm)
    {
      ConfirmMessageAsync({}, "Stop emulation", busy ? "Memory card write in progress. Stop anyway?" : "Stop this game?",
        [save_state](bool confirmed) {
          if (confirmed && System::IsValid())
            System::ShutdownSystem(save_state);
        });
    }
    else
    {
      System::ShutdownSystem(save_state);
    }
  });
}

std::optional<WindowInfo> Host::AcquireRenderWindow(RenderAPI render_api, bool fullscreen, bool exclusive_fullscreen,
                                                    Error* error)
{
  WindowInfo wi;
  wi.type = WindowInfoType::Switch;
  wi.window_handle = SwitchWindow();
  wi.surface_width = 1280;
  wi.surface_height = 720;
  wi.surface_scale = 1.0f;
  wi.surface_refresh_rate = 60.0f;
  wi.surface_format = GPUTextureFormat::RGBA8;
  return wi;
}

WindowInfoType Host::GetRenderWindowInfoType()
{
  return WindowInfoType::Switch;
}

void Host::ReleaseRenderWindow()
{
}

bool Host::CanChangeFullscreenMode(bool new_fullscreen_state)
{
  return false;
}

bool Host::CreateAuxiliaryRenderWindow(s32 x, s32 y, u32 width, u32 height, std::string_view title,
                                       std::string_view icon_name, AuxiliaryRenderWindowUserData userdata,
                                       AuxiliaryRenderWindowHandle* handle, WindowInfo* wi, Error* error)
{
  return false;
}

void Host::DestroyAuxiliaryRenderWindow(AuxiliaryRenderWindowHandle handle, s32* pos_x /* = nullptr */,
                                        s32* pos_y /* = nullptr */, u32* width /* = nullptr */,
                                        u32* height /* = nullptr */)
{
}

void Host::OpenURL(std::string_view url)
{
}

std::string Host::GetClipboardText()
{
  return std::string();
}

bool Host::CopyTextToClipboard(std::string_view text)
{
  return false;
}

static TinyString FormatDateOrTime(const char* format, std::time_t timestamp)
{
  TinyString ret;
  if (const std::optional<std::tm> ltime = Common::LocalTime(timestamp))
    ret.resize(static_cast<u32>(std::strftime(ret.data(), ret.buffer_size(), format, &ltime.value())));
  else
    ret = "Invalid";

  return ret;
}

TinyString Host::FormatDate(std::time_t timestamp, bool long_format)
{
  return FormatDateOrTime(long_format ? "%A %B %e %Y" : "%x", timestamp);
}

TinyString Host::FormatTime(std::time_t timestamp, bool long_format)
{
  return FormatDateOrTime("%X", timestamp);
}

TinyString Host::FormatDateTime(std::time_t timestamp, bool long_format)
{
  return FormatDateOrTime(long_format ? "%c" : "%X %x", timestamp);
}

void Host::SetMouseMode(bool relative, bool hide_cursor)
{
}

void Host::OnAchievementsLoginRequested(Achievements::LoginRequestReason reason)
{
}

void Host::OnAchievementsLoginSuccess(const char* username, u32 points, u32 casual_points, u32 unread_messages)
{
}

void Host::OnAchievementsActiveChanged(bool active)
{
}

void Host::OnAchievementsHardcoreModeChanged(bool enabled)
{
}

#ifdef RC_CLIENT_SUPPORTS_RAINTEGRATION

void Host::OnRAIntegrationMenuChanged()
{
}

#endif

const char* Host::GetDefaultFullscreenUITheme()
{
  return "";
}

void Host::OnInputDeviceConnected(InputBindingKey key, std::string_view identifier, std::string_view device_name)
{
  // SDL assigns the handheld or first paired controller to slot zero.
  if (WoPlay::Active() || identifier != "SDL-0")
    return;
  RunOnCoreThread([] {
    GenericInputBindingMapping mapping;
    if (!InputManager::GetGenericBindingMapping("SDL-0", &mapping))
      return;
    {
      const auto lock = Core::GetSettingsLock();
      SettingsInterface& si = *Core::GetBaseSettingsLayer();
      if (si.GetBoolValue("Switch", "PadConfigured", false) || !InputManager::MapController(si, 0, mapping, true))
        return;
      si.SetBoolValue("Switch", "PadConfigured", true);
    }
    SaveSettings();
    System::ApplySettings(false);
  });
}

void Host::OnInputDeviceDisconnected(InputBindingKey key, std::string_view identifier)
{
}

std::optional<WindowInfo> Host::GetTopLevelWindowInfo()
{
  return std::nullopt;
}

void Host::RefreshGameListAsync(bool invalidate_cache)
{
  RunOnCoreThread([invalidate_cache] {
    GameList::ScanDirectoryList dirs;
    {
      const auto lock = Core::GetSettingsLock();
      dirs = GameList::GetScanDirectoryList(*Core::GetBaseSettingsLayer());
    }
    GameList::Refresh(dirs, invalidate_cache);
  });
}

void Host::CancelGameListRefresh()
{
}

void Host::OnGameListEntriesChanged(std::span<const u32> changed_indices)
{
}


static bool RunDuckStation(int argc, char** argv, Error* error)
{
  core_thread_handle = Threading::ThreadHandle::GetForCallingThread();
  if (!Core::PerformEarlyHardwareChecks(error) || !Core::SetCriticalFolders(error))
    return false;

  const std::string path = Core::GetBaseSettingsPath();
  const bool first_run = !WoPlay::Active() && !FileSystem::FileExists(path.c_str());
  if (!Core::InitializeBaseSettingsLayer(WoPlay::Active() ? std::string{} : path, error))
    return false;
  if (first_run)
  {
    SettingsInterface& si = *Core::GetBaseSettingsLayer();
    si.SetStringValue(Settings::AUDIO_SECTION_NAME, "Backend", "SDL");
    si.SetStringValue(Settings::HOTKEYS_SECTION_NAME, "OpenPauseMenu", "SDL-0/LeftStick & SDL-0/RightStick");
    const std::string games = Path::Combine(EmuFolders::DataRoot, "games");
    if (!FileSystem::EnsureDirectoryExists(games.c_str(), false, error))
      return false;
    si.AddToStringList(GameList::CONFIG_SECTION_NAME, "RecursivePaths", games.c_str());
  }

  SettingsInterface& base = *Core::GetBaseSettingsLayer();
  if (!WoPlay::Active() && (first_run || !base.GetBoolValue("Switch", "VulkanJITDefaults", false)))
  {
    // Upgrade the forced OpenGL/interpreter settings from 0.0.1 once.
    base.SetStringValue(Settings::GPU_SECTION_NAME, "Renderer", "Vulkan");
    base.SetStringValue(Settings::CPU_SECTION_NAME, "ExecutionMode", "Recompiler");
    base.SetBoolValue("Switch", "VulkanJITDefaults", true);
    if (!Core::SaveBaseSettingsLayer(error))
      return false;
  }
  if (!Core::ProcessStartup(error))
    return false;
  if (!Core::CoreThreadInitialize(error))
  {
    Core::ProcessShutdown();
    return false;
  }
  // A WoPlay session owns its menu. Let BootSystem create the device with
  // the game backend directly, so no landing page or fade can reach the display.
  const bool direct = WoPlay::Active();
  bool started = direct || VideoThread::StartFullscreenUI(true, error);
  if (started)
  {
    ui_started = !direct;
    if (direct || (argc > 1 && argv[1] && *argv[1]))
    {
      SystemBootParameters params;
      params.path = direct ? wo_rom() : argv[1];
      if (direct)
        WoPlay::SelectBootDisc(params.path, params.media_subimage_index);
      if (direct)
      {
        params.override_fullscreen = true;
        INFO_LOG("WoPlay direct boot without native landing page");
      }
      Error boot_error;
      if (System::BootSystem(std::move(params), &boot_error) != System::BootResult::Success)
      {
        if (direct)
        {
          *error = std::move(boot_error);
          running = started = false;
        }
        else
          Host::ReportErrorAsync("Boot failed", boot_error.GetDescription());
      }
      else if (direct && System::IsValid())
      {
        // Allow runtime error/confirmation dialogs to initialize on demand.
        ui_started = true;
        wo_game_loaded();
      }
    }
    if (!WoPlay::Active())
      Host::RefreshGameListAsync(false);
    while (running)
    {
      Host::PumpMessagesOnCoreThread();
      if (!running)
        break;
      if (WoPlay::Active() && WoPlay::PauseRequested() && System::IsValid())
      {
        if (!WoPlay::Pause())
        {
          running = false;
          System::ShutdownSystem(false);
          break;
        }
      }
      if (System::IsRunning())
        System::Execute();
      else
      {
        Core::IdleUpdate();
        SwitchIdle();
      }
    }
    ui_started = false;
    if (!direct)
      VideoThread::StopFullscreenUI();
  }
  INFO_LOG("WoPlay system stopped, shutting down video thread");
  woplay_flush_core_logs();
  Core::CoreThreadShutdown();
  if (!WoPlay::Active())
    SaveSettings();
  Core::ProcessShutdown();
  return started;
}

int OpenWoPlaySession();
void StartSwitchLogging(bool session);
void StopSwitchLogging();

int main(int argc, char** argv)
{
  if (!SwitchMount())
    return EXIT_FAILURE;
  const int session = argc > 1 && argv[1] && *argv[1] ? 0 : OpenWoPlaySession();
  if (session < 0)
  {
    SwitchUnmount();
    return EXIT_FAILURE;
  }
  WoPlay::SetActive(session > 0);
  StartSwitchLogging(WoPlay::Active());
  Error error;
  Threading::Thread worker;
  worker.SetStackSize(2 * 1024 * 1024);
  const bool started = worker.Start(Worker);
  if (!started)
    Error::SetStringView(&error, "Failed to start the background worker.");
  const bool ok = started && RunDuckStation(argc, argv, &error);
  if (started)
  {
    {
      const std::lock_guard lock(jobs_mutex);
      finishing = true;
    }
    jobs_ready.Post();
    worker.Join();
  }
  if (!ok)
    ERROR_LOG("Failed to start DuckStation: {}", error.GetDescription());
  SDL_Quit();
  INFO_LOG("Switch host shutdown complete.");
  if (WoPlay::Active())
  {
    SwitchReportHeap();
    woplay_flush_core_logs();
    INFO_LOG("WoPlay return arguments: {}", wo_return_arguments());
    wo_finish(ok ? nullptr : error.GetDescription().c_str());
  }
  StopSwitchLogging();
  SwitchUnmount();
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
