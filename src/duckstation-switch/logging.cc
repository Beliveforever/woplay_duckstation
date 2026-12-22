#include "woplay/emulation/core_logging.hpp"
extern "C" int wo_open_game(const char*);

// A session is only consumed by the registered PS1 module.
int OpenWoPlaySession()
{
  try
  {
    auto session = gbastation::emulation::readSession("sdmc:/WoPlay/launch/session.bin");
    if (session.request.at("host").at("core") != "duckstation" || (session.request.at("platform") != "ps1" && session.request.at("platform") != "psx"))
      return 0;
  }
  catch (const std::exception&)
  {
    return 0;
  }
  return wo_open_game("duckstation") ? 1 : -1;
}

int StartCoreLog(bool session)
{
  using namespace gbastation;
  if (session)
  {
    for (int i = 0; i <= 4; ++i)
      if (common::loggingEnabled(static_cast<common::LogLevel>(i)))
        return i;
    return -1;
  }
  const auto settings = emulation::startCoreLogging("sdmc:/WoPlay", "ps1", "duckstation");
  return settings.enabled ? static_cast<int>(settings.level) : -1;
}
