#pragma once

#include <string>
#include <utility>
#include <vector>

namespace WoPlay {
struct Frame { float x, y, width, height; };
Frame ReadFrame(const char* value);

struct SlangLayer
{
  std::string path;
  std::vector<std::pair<std::string, float>> parameters;
};

std::vector<SlangLayer> ReadSlangLayers(const char* preset, const char* parameters);
}
