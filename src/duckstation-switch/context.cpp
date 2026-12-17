#include "util/opengl_context.h"
#include "common/error.h"
#define EGL_NO_PLATFORM_SPECIFIC_TYPES
#include <EGL/egl.h>

namespace {
class SwitchContext final : public OpenGLContext
{
  EGLDisplay display = EGL_NO_DISPLAY;
  EGLContext context = EGL_NO_CONTEXT;
  EGLConfig config = nullptr;
  EGLSurface window = EGL_NO_SURFACE;

  static bool Fail(Error* error, const char* where)
  {
    Error::SetStringFmt(error, "{} failed (EGL 0x{:x})", where, eglGetError());
    return false;
  }

public:
  bool Initialize(WindowInfo& wi, SurfaceHandle* surface, Error* error)
  {
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!display || !eglInitialize(display, nullptr, nullptr) || !eglBindAPI(EGL_OPENGL_API))
      return Fail(error, "eglInitialize");

    const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(display, attributes, &config, 1, &count) || !count)
      return Fail(error, "eglChooseConfig");

    for (int major : {4, 3})
    {
      const EGLint attrs[] = {EGL_CONTEXT_MAJOR_VERSION, major, EGL_CONTEXT_MINOR_VERSION, 3,
                              EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
      context = eglCreateContext(display, config, EGL_NO_CONTEXT, attrs);
      if (context)
      {
        m_version = {Profile::Core, major, 3};
        break;
      }
    }
    if (!context)
      return Fail(error, "eglCreateContext");
    *surface = CreateSurface(wi, error);
    return *surface && MakeCurrent(*surface, error);
  }

  ~SwitchContext() override
  {
    if (!display)
      return;
    if (IsCurrent())
      DoneCurrent();
    if (window)
      DestroySurface(window);
    if (context)
      eglDestroyContext(display, context);
    eglTerminate(display);
    eglReleaseThread();
  }

  void* GetProcAddress(const char* name) override { return reinterpret_cast<void*>(eglGetProcAddress(name)); }
  SurfaceHandle CreateSurface(WindowInfo& wi, Error* error) override
  {
    if (window || !wi.window_handle)
    {
      Error::SetStringView(error, "Switch supports one native display.");
      return nullptr;
    }
    window = eglCreateWindowSurface(display, config, reinterpret_cast<EGLNativeWindowType>(wi.window_handle), nullptr);
    if (!window)
      Fail(error, "eglCreateWindowSurface");
    else
      ResizeSurface(wi, window);
    return window;
  }
  void DestroySurface(SurfaceHandle handle) override
  {
    if (handle && handle == window)
    {
      if (IsCurrent())
        DoneCurrent();
      eglDestroySurface(display, window);
      window = EGL_NO_SURFACE;
    }
  }
  void ResizeSurface(WindowInfo& wi, SurfaceHandle handle) override
  {
    EGLint w, h;
    if (eglQuerySurface(display, handle, EGL_WIDTH, &w) && eglQuerySurface(display, handle, EGL_HEIGHT, &h) && w > 0 && h > 0)
    {
      wi.surface_width = w;
      wi.surface_height = h;
    }
  }
  bool SwapBuffers() override { return eglSwapBuffers(display, window); }
  bool IsCurrent() const override { return context && eglGetCurrentContext() == context; }
  bool MakeCurrent(SurfaceHandle handle, Error* error) override
  {
    return eglMakeCurrent(display, handle, handle, context) || Fail(error, "eglMakeCurrent");
  }
  bool DoneCurrent() override { return eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); }
  bool SupportsNegativeSwapInterval() const override { return false; }
  bool SetSwapInterval(s32 interval, Error* error) override
  {
    return eglSwapInterval(display, interval) || Fail(error, "eglSwapInterval");
  }
  std::unique_ptr<OpenGLContext> CreateSharedContext(WindowInfo&, SurfaceHandle*, Error* error) override
  {
    Error::SetStringView(error, "Shared OpenGL contexts are unavailable on Switch.");
    return {};
  }
};
} // namespace

std::unique_ptr<OpenGLContext> CreateSwitchContext(WindowInfo& wi, void** surface, Error* error)
{
  auto context = std::make_unique<SwitchContext>();
  if (!context->Initialize(wi, surface, error))
    return {};
  return context;
}
