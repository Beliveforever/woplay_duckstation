#pragma once
#include <string>

class SettingsInterface;
namespace WoPlay {
bool Active();
void SetActive(bool enabled);
void Configure(SettingsInterface& settings);
enum class Action { Menu, QuickSave, QuickLoad, Rewind, Undo };
void RequestPause(Action action = Action::Menu);
void PollUndo();
unsigned RewindLimit();
bool PauseRequested();
bool Pause();
void TraceSave(const char* phase);
void GameFrameSubmitted();
void ShutdownMenu();
void SetBIOS(std::string name);
void MissingBIOS();
void ShowBIOS();
std::string StateMedia(const char* path, unsigned& subimage);
bool HasMultipleDiscs();
bool SwitchDisc(int direction, bool notify);
void SelectBootDisc(std::string& path, unsigned& subimage);
}

