#include <switch.h>
#include <malloc.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>

void* SwitchWindow(void) { return nwindowGetDefault(); }
bool SwitchMount(void) { return R_SUCCEEDED(romfsInit()); }
void SwitchUnmount(void) { romfsExit(); }
bool SwitchRunning(void) { return appletMainLoop(); }
bool SwitchInhibitSleep(bool inhibit) { return R_SUCCEEDED(appletSetAutoSleepDisabled(inhibit)); }
void SwitchIdle(void) { svcSleepThread(8000000); }

// Only polled for the short undo window. SDL still receives all game input.
int SwitchUndoTriggers(void)
{
    static PadState pad;
    static bool initialized;
    if (!initialized)
    {
        padInitializeDefault(&pad);
        initialized = true;
    }
    padUpdate(&pad);
    const u64 buttons = padGetButtons(&pad);
    return ((buttons & HidNpadButton_ZL) ? 1 : 0) | ((buttons & HidNpadButton_ZR) ? 2 : 0);
}

static Jit arena;
static bool arena_open;

unsigned SwitchCreateCode(size_t size, void** writable, void** executable)
{
    Result result = jitCreate(&arena, size);
    if (R_FAILED(result))
        return result;
    if (arena.type != JitType_CodeMemory)
    {
        jitClose(&arena);
        return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
    }
    result = jitTransitionToExecutable(&arena);
    if (R_FAILED(result))
    {
        jitClose(&arena);
        return result;
    }
    arena_open = true;
    *writable = jitGetRwAddr(&arena);
    *executable = jitGetRxAddr(&arena);
    return 0;
}

void SwitchPublishCode(void* rw, void* rx, size_t size)
{
    armDCacheFlush(rw, size);
    armICacheInvalidate(rx, size);
}

void SwitchCloseCode(void)
{
    if (arena_open)
    {
        jitClose(&arena);
        arena_open = false;
    }
}

// newlib has no Unix ownership API for sdmc. SQLite checks these for journal creation.
uid_t geteuid(void) { return 1; }
int fchown(int fd, uid_t owner, gid_t group)
{
    errno = ENOTSUP;
    return -1;
}

// HBL can reuse the entire original override heap for the next image.
void SwitchReportHeap(void)
{
  extern void woplay_core_log(int, const char*, const char*);
  u64 pos;
  if (!envHasHeapOverride() || R_FAILED(svcGetInfo(&pos, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)))
    return;
  const u64 end = (uintptr_t)envGetHeapOverrideAddr() + envGetHeapOverrideSize();
  u64 device = 0, ipc = 0, uncached = 0, borrowed = 0;
  while (pos < end)
  {
    MemoryInfo info;
    u32 page;
    if (R_FAILED(svcQueryMemory(&info, &page, pos)) || info.addr + info.size <= pos)
    {
      woplay_core_log(3, "Host", "Exit heap query incomplete");
      return;
    }
    const u64 next = info.addr + info.size < end ? info.addr + info.size : end;
    if (info.device_refcount || (info.attr & MemAttr_IsDeviceMapped)) device += next - pos;
    if (info.ipc_refcount || (info.attr & MemAttr_IsIpcMapped)) ipc += next - pos;
    if (info.attr & MemAttr_IsUncached) uncached += next - pos;
    if (info.attr & MemAttr_IsBorrowed) borrowed += next - pos;
    pos = next;
  }
  char report[160];
  snprintf(report, sizeof(report), "Exit heap bytes device=%lu ipc=%lu uncached=%lu borrowed=%lu",
           (unsigned long)device, (unsigned long)ipc, (unsigned long)uncached, (unsigned long)borrowed);
  woplay_core_log(2, "Host", report);
}
