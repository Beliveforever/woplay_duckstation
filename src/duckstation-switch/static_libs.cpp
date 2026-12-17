#include "common/error.h"
#include "dyn_freetype.h"
#include "dyn_plutosvg.h"
#include "util/dyn_libjpeg.h"
#include "util/dyn_libpng.h"
#include "util/dyn_libwebp.h"
#include "util/dyn_libzip.h"
#include "util/dyn_sdl.h"
#include "util/dyn_shaderc.h"
#include "util/dyn_spirv_cross.h"
#include "util/dyn_sqlite.h"

// Use the core's symbol lists to bind the static archives in the NRO.
#define BIND(name) &::name,
DynFreeType g_dyn_freetype{DYN_FREETYPE_FUNCTIONS(BIND)};
bool DynFreeType::Open(Error*) { return true; }
DynPlutoSvg g_dyn_plutosvg{DYN_PLUTOSVG_FUNCTIONS(BIND)};
bool DynPlutoSvg::Open(Error*) { return true; }
DynLibJPEG g_dyn_libjpeg{DYN_LIBJPEG_FUNCTIONS(BIND)};
bool DynLibJPEG::Open(Error*) { return true; }
DynLibPNG g_dyn_libpng{DYN_LIBPNG_FUNCTIONS(BIND)};
bool DynLibPNG::Open(Error*) { return true; }
DynLibWebP g_dyn_libwebp{DYN_LIBWEBP_FUNCTIONS(BIND)};
bool DynLibWebP::Open(Error*) { return true; }
DynLibZip g_dyn_libzip{DYN_LIBZIP_FUNCTIONS(BIND)};
bool DynLibZip::Open(Error*) { return true; }
DynSqlite g_dyn_sqlite{DYN_SQLITE_FUNCTIONS(BIND)};
bool DynSqlite::Open(Error* error)
{
  // SQLite's Unix VFS otherwise prepends the working directory to sdmc:/ paths.
  // The Switch host has exclusive access to its local cache databases.
  static const bool initialized = [] {
    sqlite3_vfs* base = sqlite3_vfs_find("unix-none");
    if (!base)
      return false;
    static sqlite3_vfs vfs = *base;
    vfs.pNext = nullptr;
    vfs.zName = "switch-sdmc";
    vfs.xFullPathname = [](sqlite3_vfs*, const char* name, int size, char* out) {
      const size_t length = std::strlen(name);
      if (length >= static_cast<size_t>(size) || !std::string_view(name).starts_with("sdmc:/"))
        return SQLITE_CANTOPEN;
      std::memcpy(out, name, length + 1);
      return SQLITE_OK;
    };
    return sqlite3_vfs_register(&vfs, 1) == SQLITE_OK;
  }();
  if (!initialized)
    Error::SetStringView(error, "Could not initialize the Switch SQLite filesystem.");
  return initialized;
}
DynSDL g_dyn_sdl{DYN_SDL_FUNCTIONS(BIND)};
bool DynSDL::Open(Error*) { return true; }
#undef BIND

bool DynSDL::InitSubSystem(SDL_InitFlags flags, Error* error)
{
  if (::SDL_InitSubSystem(flags))
    return true;
  Error::SetStringView(error, ::SDL_GetError());
  return false;
}

void DynSDL::QuitSubSystem(SDL_InitFlags flags) { ::SDL_QuitSubSystem(flags); }

// Switch uses statically linked glslang for Vulkan GLSL.
DynShaderc g_dyn_shaderc{};
#define NX_CROSS_BIND(F) &::F,
DynSpirvCross g_dyn_spirv_cross{DYN_SPIRV_CROSS_FUNCTIONS(NX_CROSS_BIND)};
#undef NX_CROSS_BIND
bool DynShaderc::Open(Error* error)
{
  Error::SetStringView(error, "Shaderc is unavailable on Switch.");
  return false;
}
void DynShaderc::Close() {}
bool DynSpirvCross::Open(Error*) { return true; }

