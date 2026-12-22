#pragma once

#include "state_menu.h"
#include "util/ini_settings_interface.h"

#include <array>
#include <vector>

class Image;
namespace WoPlay {
unsigned CurrentDiscNumber();

class StateSlots final : public WoStateMenu
{
public:
  explicit StateSlots(const char* directory);
  int capacity(Group g) const override { return static_cast<int>(rows[g].size()); }
  Entry entry(Group g, int n) const override;
  void renameSlot(Group g, int n, const char* title) override;
  void expand(Group g) override;
  void erase(Group g, int n) override;
  int Pick(Group g, bool writing) const;
  bool Save(Group g, int n, Image* preview = nullptr);
  bool Load(Group g, int n);
  void RememberDisc(const std::string& path, u32 subimage);

private:
  struct Row
  {
    std::string key, path, preview, name, date;
    u64 order = 0;
    bool occupied = false;
  };

  Row MakeRow(Group g, int n) const;
  bool Commit();
  std::string dir;
  INISettingsInterface index;
  std::array<std::vector<Row>, Groups> rows;
  u64 sequence = 0;
  bool writable = true;
};
} // namespace WoPlay

