#pragma once

#include "state_menu.h"
#include "util/ini_settings_interface.h"
#include "common/move_only_function.h"
#include "common/timer.h"

#include <array>
#include <future>
#include <vector>

class Image;
namespace WoPlay {
unsigned CurrentDiscNumber();

class StateSlots final
{
public:
  using Group = WoStateMenu::Group;
  using Entry = WoStateMenu::Entry;
  using enum WoStateMenu::Group;
  explicit StateSlots(const char* directory);
  int capacity(Group g) const { return static_cast<int>(rows[g].size()); }
  Entry entry(Group g, int n) const;
  void renameSlot(Group g, int n, const char* title);
  void expand(Group g);
  void erase(Group g, int n);
  int Pick(Group g, bool writing) const;
  enum class SaveResult { Failed, Saved, IndexFailed };
  SaveResult Save(Group g, int n, Image& preview);
  bool BeginSave(Group g, int n, Image* preview, MoveOnlyFunction<Image()> deferred_preview = {});
  bool SaveReady() const;
  SaveResult FinishSave();
  bool Load(Group g, int n);
  void RememberDisc(const std::string& path, u32 subimage);

private:
  // Only the core thread reads or updates the slot index while a save is running.
  struct Write
  {
    Group group;
    int slot;
    u32 frame, disc;
    std::string media;
    u32 subimage;
    Timer elapsed;
    std::future<bool> result;
  };
  Write write{};

  struct Row
  {
    std::string key, path, preview, name, date;
    u64 order = 0;
    bool occupied = false;
  };

  Row MakeRow(Group g, int n) const;
  void ReadSlot(Row& row, u32 fallback_time, bool multi);
  bool Commit();
  std::string dir;
  INISettingsInterface index;
  std::array<std::vector<Row>, Groups> rows;
  u64 sequence = 0;
  bool writable = true;
};
} // namespace WoPlay

