#include "state_slots.h"
#include "woplay.h"
#include "native_game.h"
#include "core/cdrom.h"
#include "util/cd_image.h"
#include "core/system.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"
#include "common/string_util.h"
#include "common/timer.h"
#include <algorithm>
#include <ctime>
#include <future>
#include <fmt/format.h>
#include <map>

LOG_CHANNEL(Host);

namespace WoPlay {
static constexpr const char* prefixes[] = {"slot", "auto", "cycle"};
static constexpr int max_slots = 9999;

static unsigned DiscNumber(const std::string& media, unsigned subimage)
{
  if (media.empty())
    return 0;
  if (CDROM::GetMedia() && CDROM::GetMedia()->HasSubImages() && media == CDROM::GetMediaPath())
    return subimage + 1;
  for (unsigned i = 0; const char* path = wo_disc_path(i); ++i)
    if (path == media)
      return i + 1;
  return 0;
}

unsigned CurrentDiscNumber()
{
  return CDROM::HasMedia() ? DiscNumber(CDROM::GetMediaPath(), CDROM::GetCurrentSubImage()) : 0;
}

StateSlots::Row StateSlots::MakeRow(Group g, int n) const
{
  Row row;
  row.key = fmt::format("{}-{}", prefixes[g], n);
  row.path = Path::Combine(dir, row.key + ".sav");
  row.preview = Path::ReplaceExtension(row.path, "png");
  return row;
}

StateSlots::StateSlots(const char* directory) : dir(directory), index(Path::Combine(dir, "slots.ini"))
{
  Error error;
  if (FileSystem::FileExists(index.GetPath().c_str()) && !index.Load(&error))
  {
    writable = false;
    ERROR_LOG("WoPlay state index unavailable: {}", error.GetDescription());
  }
  FileSystem::FindResultsArray files;
  FileSystem::FindFiles(directory, "*.sav", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_RELATIVE_PATHS, &files);
  std::map<std::string, std::time_t> times;
  for (const auto& file : files)
    times.emplace(file.FileName, file.ModificationTime);

  const bool multi = HasMultipleDiscs();
  for (const auto g : {Manual, Auto, Cycle})
  {
    int size = std::clamp(index.GetIntValue("capacity", prefixes[g], 10), 10, max_slots);
    // Recover any expanded slots even if just the original .sav files were copied.
    const std::string prefix = std::string(prefixes[g]) + "-";
    for (const auto& [name, stamp] : times)
    {
      if (!name.starts_with(prefix) || !name.ends_with(".sav"))
        continue;
      const int n = StringUtil::FromChars<int>(std::string_view(name).substr(prefix.size(), name.size()-prefix.size()-4)).value_or(0);
      if (n > size && n <= max_slots && name == fmt::format("{}{}.sav", prefix, n))
        size = n;
    }
    rows[g].reserve(size);
    for (int n = 1; n <= size; n++)
    {
      auto& row = rows[g].emplace_back(MakeRow(g, n));
      const char* key = row.key.c_str();
      row.name = index.GetStringValue("name", key);
      const auto it = times.find(row.key + ".sav");
      if (it == times.end())
        continue;
      ReadSlot(row, static_cast<u32>(std::max<std::time_t>(0, it->second)), multi);
    }
  }
}

void StateSlots::ReadSlot(Row& row, u32 fallback_time, bool multi)
{
  const char* key = row.key.c_str();
  row.date.clear();
  row.occupied = true;
  const std::time_t when = index.GetUIntValue("time", key, fallback_time);
  row.order = StringUtil::FromChars<u64>(index.GetStringViewValue("order", key)).value_or(u64(when) * 1000);
  sequence = std::max(sequence, row.order);
  std::tm local{};
  char text[40];
  if (when && localtime_r(&when, &local) && std::strftime(text, sizeof(text), multi ? "%y-%m-%d %H:%M" : "%Y-%m-%d %H:%M:%S", &local))
    row.date = text;
  if (multi)
  {
    unsigned subimage = index.GetUIntValue("subimage", key, 0);
    auto media = index.GetStringValue("media", key);
    if (media.empty())
      media = StateMedia(row.path.c_str(), subimage); // Existing .sav, header only.
    const unsigned disc = DiscNumber(media, subimage);
    row.date = fmt::format("{} · {}", disc ? fmt::format("光盘 {}", disc) : "光盘未知", row.date);
  }
}

WoStateMenu::Entry StateSlots::entry(Group g, int n) const
{
  if (n < 1 || n > capacity(g))
    return {false, "", "", ""};
  const auto& row = rows[g][n-1];
  return {row.occupied, row.name.c_str(), row.date.c_str(), row.occupied ? row.preview.c_str() : ""};
}

bool StateSlots::Commit()
{
  Error error;
  if (index.Save(&error))
    return true;
  ERROR_LOG("WoPlay slot metadata: {}", error.GetDescription());
  // A transient write error must not disable all later saves or exit.
  // Only a failure to load the original index makes the session read-only.
  index.SetDirty(false);
  return false;
}

void StateSlots::expand(Group g)
{
  const int n = capacity(g) + 1;
  if (!writable || n > max_slots)
    return;
  index.SetIntValue("capacity", prefixes[g], n);
  if (Commit())
    rows[g].push_back(MakeRow(g, n));
  else
  {
    index.SetIntValue("capacity", prefixes[g], n - 1);
    index.SetDirty(false);
  }
}

void StateSlots::renameSlot(Group g, int n, const char* title)
{
  if (!writable || n < 1 || n > capacity(g) || !title || std::strpbrk(title, "\r\n"))
    return;
  auto& row = rows[g][n-1];
  index.SetStringValue("name", row.key.c_str(), title);
  if (Commit())
    row.name = title;
  else
  {
    index.SetStringValue("name", row.key.c_str(), row.name.c_str());
    index.SetDirty(false);
  }
}

void StateSlots::erase(Group g, int n)
{
  if (!writable || !entry(g, n).occupied)
    return;
  auto& row = rows[g][n-1];
  if (!FileSystem::DeleteFile(row.path.c_str()))
    return;
  FileSystem::DeleteFile(row.preview.c_str());
  for (const char* section : {"name", "time", "order", "media", "subimage"})
    index.DeleteValue(section, row.key.c_str());
  row = MakeRow(g, n);
  Commit();
}

int StateSlots::Pick(Group g, bool writing) const
{
  int best = 0;
  for (int n = 1; n <= capacity(g); n++)
  {
    const auto& row = rows[g][n-1];
    if (!row.occupied)
    {
      if (writing)
        return n;
      continue;
    }
    if (!best || (writing ? row.order < rows[g][best-1].order : row.order > rows[g][best-1].order))
      best = n;
  }
  return best;
}

StateSlots::SaveResult StateSlots::Save(Group g, int n, Image& preview)
{
  return BeginSave(g, n, &preview) ? FinishSave() : SaveResult::Failed;
}

bool StateSlots::BeginSave(Group g, int n, Image* preview, MoveOnlyFunction<Image()> deferred_preview)
{
  if (!writable || n < 1 || n > capacity(g) || write.result.valid())
    return false;
  auto& row = rows[g][n-1];
  Error error;
  write = {g, n, System::GetFrameNumber(), CurrentDiscNumber(), CDROM::HasMedia() ? CDROM::GetMediaPath() : std::string(),
           CDROM::HasMedia() ? CDROM::GetCurrentSubImage() : 0, Timer(), {}};
  if (!deferred_preview)
    TraceSave(row.key.c_str());
  std::promise<bool> done;
  auto result = done.get_future();
  // The worker owns only the serialized state and returns the file commit result.
  auto complete = [done = std::move(done)](bool ok, const Error& err) mutable {
    if (!ok)
      ERROR_LOG("Writing WoPlay state failed: {}", err.GetDescription());
    done.set_value(ok);
  };
  if (!System::SaveState(row.path, &error, false, g == Auto, std::move(complete), preview, row.preview,
                         std::move(deferred_preview)))
  {
    ERROR_LOG("Preparing {} failed: {}", row.key, error.GetDescription());
    return false;
  }
  write.result = std::move(result);
  return true;
}

bool StateSlots::SaveReady() const
{
  return write.result.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

StateSlots::SaveResult StateSlots::FinishSave()
{
  if (!write.result.get())
    return SaveResult::Failed;
  const auto& [g, n, frame, disc, media, subimage, elapsed, result] = write;
  auto& row = rows[g][n-1];
  // FAT timestamps can be missing or identical for multiple consecutive quick saves.
  const u32 now = static_cast<u32>(std::max<std::time_t>(0, std::time(nullptr)));
  sequence = std::max(sequence + 1, u64(now) * 1000);
  index.SetUIntValue("time", row.key.c_str(), now);
  index.SetStringValue("order", row.key.c_str(), std::to_string(sequence));
  if (!media.empty())
  {
    index.SetStringValue("media", row.key.c_str(), media.c_str());
    index.SetUIntValue("subimage", row.key.c_str(), subimage);
    if (g == Auto && HasMultipleDiscs())
    {
      index.SetStringValue("Disc", "Last", media.c_str());
      index.SetUIntValue("Disc", "Index", subimage);
    }
  }
  else
  {
    index.DeleteValue("media", row.key.c_str());
    index.DeleteValue("subimage", row.key.c_str());
  }
  TraceSave("state committed, updating slot");
  const bool indexed = Commit();
  ReadSlot(row, now, HasMultipleDiscs());
  INFO_LOG("Saved WoPlay {} frame {} disc {} in {:.1f} ms, indexed={}", row.key, frame, disc,
           elapsed.GetTimeMilliseconds(), indexed);
  return indexed ? SaveResult::Saved : SaveResult::IndexFailed;
}

void StateSlots::RememberDisc(const std::string& path, u32 subimage)
{
  if (!writable)
    return;
  index.SetStringValue("Disc", "Last", path.c_str());
  index.SetUIntValue("Disc", "Index", subimage);
  Commit();
}

bool StateSlots::Load(Group g, int n)
{
  if (!entry(g, n).occupied)
    return false;
  const auto& row = rows[g][n-1];
  Error error;
  const unsigned previous = CurrentDiscNumber();
  if (!System::LoadState(row.path.c_str(), &error, true, true).value_or(false))
  {
    ERROR_LOG("Load {} failed: {}", row.key, error.GetDescription());
    return false;
  }
  const unsigned disc = CurrentDiscNumber();
  if (disc && disc != previous)
    RememberDisc(CDROM::GetMediaPath(), CDROM::GetCurrentSubImage());
  INFO_LOG("Loaded WoPlay {} frame {} disc {} -> {}", row.key, System::GetFrameNumber(), previous, disc);
  return true;
}
} // namespace WoPlay

