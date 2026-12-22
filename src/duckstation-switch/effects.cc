#include "effects.h"
#include "woplay/emulation/shader_stack.hpp"
#include <cmath>
#include "woplay/emulation/display_frame.hpp"

WoPlay::Frame WoPlay::ReadFrame(const char* value)
{
  const auto f = woplay::DisplayFrame::read(value);
  return {f.x, f.y, f.width, f.height};
}

std::vector<WoPlay::SlangLayer> WoPlay::ReadSlangLayers(const char* preset, const char* parameters)
{
  std::vector<SlangLayer> layers;
  for (const auto& path : RFSlang::decode(preset))
    layers.push_back({path, {}});
  const auto edits = nlohmann::json::parse(parameters, nullptr, false);
  if (!edits.is_object())
    return layers;
  for (const auto& [key, value] : edits.items())
  {
    if (!value.is_number() || !std::isfinite(value.get<float>()))
      continue;
    const auto name = key.substr(key.find(':') + 1);
    if (name.empty() || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") !=
                          std::string::npos || name == "ShaderName" || name == "StageEnabled")
      continue;
    for (size_t i = 0; i < layers.size(); ++i)
    {
      if (RFSlang::key(i, name) == key)
        layers[i].parameters.emplace_back(name, value.get<float>());
    }
  }
  return layers;
}
