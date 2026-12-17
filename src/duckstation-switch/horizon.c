#include <switch.h>
#include <malloc.h>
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
