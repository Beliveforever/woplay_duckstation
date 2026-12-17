// SPDX-FileCopyrightText: 2019-2025 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: CC-BY-NC-ND-4.0

#pragma once

#include "common/types.h"

inline constexpr u32 BASE_SHADER_CACHE_VERSION = 52;
#ifdef __SWITCH__
// Switch batch fragment shaders use float32 modulation. The archive stores a 16-bit key.
inline constexpr u32 SHADER_CACHE_VERSION = BASE_SHADER_CACHE_VERSION | 0x8000u;
#else
inline constexpr u32 SHADER_CACHE_VERSION = BASE_SHADER_CACHE_VERSION;
#endif

// Used to tag opaque keys.
enum class ShaderCacheKeyType : u16
{
  HWBatchVertex,
  HWBatchFragment,
};
