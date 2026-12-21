#!/usr/bin/env bash
# Run with MSYS2 bash -o igncr on a Windows checkout.
set -euo pipefail
cd "$(dirname "$0")/.."
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export DEVKITA64="${DEVKITA64:-$DEVKITPRO/devkitA64}"
export PATH="/usr/bin:/mingw64/bin:$DEVKITPRO/tools/bin:$DEVKITA64/bin:$PATH"

deps=build-nx/deps
mkdir -p "$deps"
fetch() {
  local name=$1 hash=$2 url=$3
  local archive="$deps/$name.tar.gz" dir="$deps/$name"
  if [[ ! -f "$archive" ]] || ! echo "$hash  $archive" | sha256sum -c --status; then
    curl --retry 3 -fsSL "$url" -o "$archive.part"
    echo "$hash  $archive.part" | sha256sum -c -
    mv "$archive.part" "$archive"
  fi
  if [[ ! -f "$dir/.complete" ]] || [[ $(cat "$dir/.complete") != "$hash" ]]; then
    mkdir -p "$dir"
    tar -xzf "$archive" --strip-components=1 --exclude='*/LazarusTest/*' -C "$dir"
    echo "$hash" > "$dir/.complete"
  fi
}
fetch plutosvg 78561b571ac224030cdc450ca2986b4de915c2ba7616004a6d71a379bffd15f3 https://codeload.github.com/sammycage/plutosvg/tar.gz/refs/tags/v0.0.7
fetch plutovg 7bd4e79ce18b1d47517e7e91fbb7cf19d4f01942804a519bc7c0bf32b6325dd5 https://codeload.github.com/sammycage/plutovg/tar.gz/refs/tags/v1.3.2
fetch shaderc 98c303da70dbe2470b3d682b1c0855ef75fbfdd183997f06014bfc087d1c619d https://codeload.github.com/google/shaderc/tar.gz/7508f836c9b7a96963b50fcde9fafa97defc7b87
fetch libzip 82e9f2f2421f9d7c2466bbc3173cd09595a88ea37db0d559a9d0a2dc60dc722e https://libzip.org/download/libzip-1.11.4.tar.gz
fetch soundtouch 43b23dfac2f64a3aff55d64be096ffc7b73842c3f5665caff44975633a975a99 https://www.surina.net/soundtouch/soundtouch-2.3.3.tar.gz

python=(python3)
if command -v py >/dev/null; then python=(py -3); fi
export PYTHONPATH="$deps/font-tools"
if ! "${python[@]}" -B -c "import fontTools.ttLib.woff2, brotli" 2>/dev/null; then
  "${python[@]}" -m pip install --disable-pip-version-check --target "$PYTHONPATH" --upgrade fonttools==4.60.1 brotli==1.2.0
fi
font=data/resources/fonts/fa-solid-900.woff2
if [[ ! -s "$deps/fa-solid-900.ttf" || "$font" -nt "$deps/fa-solid-900.ttf" ]]; then
  "${python[@]}" -B -c 'from fontTools.ttLib.woff2 import decompress; decompress("data/resources/fonts/fa-solid-900.woff2", "build-nx/deps/fa-solid-900.ttf")'
fi
mesa=${MESA_SDK:-../mesa-switch/mesa-unified-install-26.3.1/opt/devkitpro/portlibs/switch}
archive="$mesa/lib/libvulkan.a"
[[ -s "$archive" ]] || { echo "Missing mesa-switch archive $archive" >&2; exit 1; }
# Localize the ICD's vk* exports so DuckStation's PFN variables remain independent.
hash=$(sha256sum "$archive" scripts/build-switch.sh | sha256sum | cut -d' ' -f1)
if [[ ! -s "$deps/mesa-vulkan.o" || ! -f "$deps/mesa.sha256" || $(cat "$deps/mesa.sha256") != "$hash" ]]; then
  aarch64-none-elf-ld -r -u vk_icdGetInstanceProcAddr -u vk_icdNegotiateLoaderICDInterfaceVersion \
    -u vk_icdGetPhysicalDeviceProcAddr --start-group "$archive" --end-group -o "$deps/icd.o"
  aarch64-none-elf-nm -g --defined-only "$deps/icd.o" | awk '$NF ~ /^vk[A-Z]/ {print $NF}' | sort -u > "$deps/vk-exports"
  test -s "$deps/vk-exports"
  aarch64-none-elf-objcopy --localize-symbols="$deps/vk-exports" "$deps/icd.o" "$deps/mesa-vulkan.o"
  echo "$hash" > "$deps/mesa.sha256"
fi
# DuckStation distributes both databases as ready-to-read zip resources.
for db in cheats patches; do
  if [[ ! -s "$deps/$db.zip" ]]; then
    curl --retry 3 -fsSL "https://github.com/duckstation/chtdb/releases/download/latest/$db.zip" -o "$deps/$db.zip.part"
    "${python[@]}" -B -c 'import sys, zipfile
with zipfile.ZipFile(sys.argv[1]) as db:
    if not db.namelist() or db.testzip(): raise SystemExit("Invalid DuckStation database")' "$deps/$db.zip.part"
    mv "$deps/$db.zip.part" "$deps/$db.zip"
  fi
done
sdk=build-nx/core-sdk
cmake -S woplay-sdk/tools/cores/native -B "$sdk" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DWOPLAY_SIMPLE_VULKAN=ON -DWOPLAY_MESA="$(cd "$mesa" && pwd)"
cmake --build "$sdk" --target woplay_native woplay_vulkan_menu_bundle -j "${JOBS:-6}"
cmake -S . -B build-nx -DMESA_SDK="$(cd "$mesa" && pwd)" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Switch.cmake" \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build build-nx --target duckstation-nx_nro -j "${JOBS:-6}"
version=$("${python[@]}" -c 'import json;print(json.load(open("gbastation/module.json"))["version"])')
"${python[@]}" -B woplay-sdk/tools/cores/native/package.py . switch build-nx/duckstation.nro "build-nx/duckstation-switch-$version.zip"
sha256sum build-nx/duckstation.nro "build-nx/duckstation-switch-$version.zip"

