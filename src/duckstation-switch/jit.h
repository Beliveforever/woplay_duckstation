#pragma once

#include <cstdint>

// Cache pointers, entry points, and branch targets use executable addresses.
// Only the assembler and explicit patch writes use the writable alias.
namespace SwitchJit {
extern uintptr_t rx_delta;

inline unsigned char* Writable(void* rx)
{
  return reinterpret_cast<unsigned char*>(reinterpret_cast<uintptr_t>(rx) - rx_delta);
}

template<typename T>
inline T Executable(T rw)
{
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(rw) + rx_delta);
}
} // namespace SwitchJit
