#include "common/log.h"

extern int StartCoreLog(bool);
extern "C" void woplay_core_log(int severity, const char* category, const char* message);
extern "C" void woplay_flush_core_logs();

static void ForwardLog(void*, Log::MessageCategory category, const char*, std::string_view message)
{
  const auto level = Log::UnpackLevel(category);
  const int severity = level == Log::Level::Error ? 4 : level == Log::Level::Warning ? 3 :
                       level == Log::Level::Info ? 2 : level == Log::Level::Trace ? 0 : 1;
  woplay_core_log(severity, Log::GetChannelName(Log::UnpackChannel(category)), std::string(message).c_str());
}

void StartSwitchLogging(bool session)
{
  const auto level = StartCoreLog(session);
  constexpr Log::Level levels[] = {Log::Level::Trace, Log::Level::Debug, Log::Level::Info,
                                   Log::Level::Warning, Log::Level::Error};
  Log::SetLogLevel(level < 0 ? Log::Level::None : levels[level]);
  Log::RegisterCallback(ForwardLog, nullptr);
}

void StopSwitchLogging()
{
  Log::UnregisterCallback(ForwardLog, nullptr);
  woplay_flush_core_logs();
}
