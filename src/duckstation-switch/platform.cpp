#include "common/crash_handler.h"
#include "common/error.h"
#include "common/memmap.h"
#include "core/discord_presence.h"
#include "core/gdb_server.h"
#include <malloc.h>
#include "jit.h"
#include "common/log.h"

LOG_CHANNEL(Recompiler);
extern "C" unsigned SwitchCreateCode(size_t, void**, void**);
extern "C" void SwitchPublishCode(void*, void*, size_t);
extern "C" void SwitchCloseCode();
uintptr_t SwitchJit::rx_delta = 0;

namespace MemMap {
u32 GetRuntimePageSize() { return 4096; }
std::string GetFileMappingName(const char*) { return {}; }

// With fastmem disabled the two RAM views can use the same heap allocation.
void* CreateSharedMemory(const char*, size_t size, Error* error)
{
  void* block = memalign(HOST_PAGE_SIZE, size);
  if (!block)
    Error::SetStringView(error, "Insufficient Switch memory for emulated RAM");
  else
    std::memset(block, 0, size);
  return block;
}
void DeleteSharedMemory(const char*) {}
void DestroySharedMemory(void* ptr) { free(ptr); }
void* MapSharedMemory(void* handle, size_t offset, void* base, size_t, PageProtect mode)
{
  if (!handle || base || mode == PageProtect::ReadExecute || mode == PageProtect::ReadWriteExecute)
    return nullptr;
  return static_cast<u8*>(handle) + offset;
}
void UnmapSharedMemory(void*, size_t) {}
bool MemProtect(void*, size_t, PageProtect mode) { return mode == PageProtect::ReadWrite; }
void* MemReserve(size_t size) { return memalign(HOST_PAGE_SIZE, size); }
bool MemCommit(void* ptr, size_t, PageProtect mode) { return ptr && mode == PageProtect::ReadWrite; }
void MemRelease(void* ptr, size_t) { free(ptr); }
void* AllocateJITMemory(size_t size)
{
  void* rw = nullptr;
  void* rx = nullptr;
  const unsigned result = SwitchCreateCode(size, &rw, &rx);
  if (result || !rw || !rx || rw == rx)
  {
    ERROR_LOG("Cannot create libnx CodeMemory (result 0x{:x}).", result);
    SwitchCloseCode();
    return nullptr;
  }
  SwitchJit::rx_delta = reinterpret_cast<uintptr_t>(rx) - reinterpret_cast<uintptr_t>(rw);
  INFO_LOG("ARM64 JIT allocated {} MiB of dual-mapped CodeMemory", size >> 20);
  return rx;
}
void ReleaseJITMemory(void*, size_t)
{
  SwitchCloseCode();
  SwitchJit::rx_delta = 0;
}
void FlushInstructionCache(void* ptr, size_t size)
{
  if (size)
    SwitchPublishCode(SwitchJit::Writable(ptr), ptr, size);
}
}

namespace CrashHandler {
bool Install(CleanupHandler) { return false; }
void SetWriteDirectory(std::string_view) {}
void WriteDumpForCaller(std::string_view message) { std::fprintf(stderr, "%.*s\n", int(message.size()), message.data()); }
}

// No desktop RPC or debugger services on Horizon.
namespace DiscordPresence {
bool Initialize() { return false; }
void Shutdown() {}
void Poll() {}
void Update(bool) {}
void UpdateDetails(std::string_view, std::string_view) {}
}
namespace GDBServer {
bool Initialize(u16) { return false; }
bool HasAnyClients() { return false; }
void Shutdown() {}
void OnSystemPaused() {}
void OnSystemResumed() {}
}


#include "util/cd_image.h"

std::vector<std::pair<std::string, std::string>> CDImage::GetDeviceList() { return {}; }
bool CDImage::IsDeviceName(const char*) { return false; }
std::unique_ptr<CDImage> CDImage::OpenDeviceImage(const char*, Error* error)
{
  Error::SetStringView(error, "Physical disc drives are unavailable on Switch.");
  return {};
}
