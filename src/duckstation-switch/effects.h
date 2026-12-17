#pragma once

#include <string>
#include <utility>
#include <vector>

namespace WoPlay {
struct SlangLayer
{
  std::string path;
  std::vector<std::pair<std::string, float>> parameters;
};

std::vector<SlangLayer> ReadSlangLayers(const char* preset, const char* parameters);
}
