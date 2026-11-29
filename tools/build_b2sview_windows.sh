#!/usr/bin/env bash
#
# Cross compile the standalone b2sview Windows executable with mingw-w64.
#
#   ./tools/build_b2sview_windows.sh            # x64, Release
#   ./tools/build_b2sview_windows.sh x64 Debug
#
# Output: build-b2sview-win-<arch>/b2sview.exe (+ the mingw runtime DLLs, so the
# folder is self contained).
#
# Dependencies: cmake, and the mingw-w64 toolchain:
#   Debian/Ubuntu:  sudo apt install mingw-w64
#   MSYS2 UCRT64:   pacman -S mingw-w64-ucrt-x64_64-gcc (see the b2s-plugin workflow)
#
# The standalone project needs a few third party headers which are not committed
# (third-party/include is provided by tools/external.sh in a full checkout); they
# are fetched on first use, like the b2s plugin build fetches the PinMAME header.

set -euo pipefail

ARCH="${1:-x64}"
CONFIG="${2:-Release}"

cd "$(dirname "${BASH_SOURCE[0]}")/.."

case "${ARCH}" in
   x64) CXX=x86_64-w64-mingw32-g++ ;;
   x86) CXX=i686-w64-mingw32-g++ ;;
   *) echo "usage: $0 [x64|x86] [Release|Debug]" >&2; exit 1 ;;
esac

if ! command -v "${CXX}" >/dev/null; then
   echo "${CXX} not found; install mingw-w64 (Debian/Ubuntu: sudo apt install mingw-w64)" >&2
   exit 1
fi

fetch() { # fetch <path> <url>, no overwrite, no partial files
   local dest="$1" url="$2"
   if [ ! -s "${dest}" ]; then
      mkdir -p "$(dirname "${dest}")"
      echo "Fetching ${dest}"
      curl -fsSL "${url}" -o "${dest}.tmp"
      mv "${dest}.tmp" "${dest}"
   fi
}

fetch third-party/include/stb_image.h      https://raw.githubusercontent.com/nothings/stb/master/stb_image.h
fetch third-party/include/stb_image_write.h https://raw.githubusercontent.com/nothings/stb/master/stb_image_write.h
fetch third-party/include/tinyxml2/tinyxml2.h  https://raw.githubusercontent.com/leethomason/tinyxml2/10.0.0/tinyxml2.h
fetch third-party/include/tinyxml2/tinyxml2.cpp https://raw.githubusercontent.com/leethomason/tinyxml2/10.0.0/tinyxml2.cpp
fetch third-party/include/pinmame/PinMAMEPlugin.h https://raw.githubusercontent.com/vpinball/pinmame/master/src/libpinmame/PinMAMEPlugin.h

BUILD_DIR="build-b2sview-win-${ARCH}"

cmake -S apps/b2sview -B "${BUILD_DIR}" \
   -DCMAKE_BUILD_TYPE="${CONFIG}" \
   -DCMAKE_SYSTEM_NAME=Windows \
   -DCMAKE_SYSTEM_PROCESSOR="$([ "${ARCH}" = x64 ] && echo AMD64 || echo x86)" \
   -DCMAKE_CXX_COMPILER="${CXX}" \
   -DCMAKE_C_COMPILER="${CXX%++}-gcc"

cmake --build "${BUILD_DIR}" --parallel "$(nproc)"

if [ -f "${BUILD_DIR}/b2sview.exe" ]; then
   # Ship the mingw runtime next to the executable (the MSVC CI build uses the static runtime)
   for dll in libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll; do
      for d in /c/msys64/ucrt64/bin /usr/bin /usr/x86_64-w64-mingw32/bin; do
         if [ -f "${d}/${dll}" ]; then cp -n "${d}/${dll}" "${BUILD_DIR}/" 2>/dev/null || true; break; fi
      done
   done
   echo "built ${BUILD_DIR}/b2sview.exe"
fi
