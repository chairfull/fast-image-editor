#!/bin/sh
set -e
cd "$(dirname "$0")"
# VM sysroot (Qt6) if present; user's machine uses system Qt6.
EXTRA=""
if [ -d "$HOME/workspace/photon-sysroot/usr" ] && [ -z "$CMAKE_PREFIX_PATH" ]; then
  SYS="$HOME/workspace/photon-sysroot/usr"
  export CMAKE_PREFIX_PATH="$SYS"
  export LD_LIBRARY_PATH="$SYS/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
  EXTRA="-DOpenGL_GL_PREFERENCE=GLVND -DOPENGL_glx_LIBRARY=$SYS/lib/x86_64-linux-gnu/libOpenGL.so.0 -DOPENGL_opengl_LIBRARY=$SYS/lib/x86_64-linux-gnu/libOpenGL.so.0 -DOPENGL_egl_LIBRARY=$SYS/lib/x86_64-linux-gnu/libEGL.so.1 -DCMAKE_BUILD_RPATH=$SYS/lib/x86_64-linux-gnu"
fi
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release $EXTRA "$@"
cmake --build build -j"$(nproc)"
if [ -n "$SYS" ]; then
  printf '[Paths]\nPrefix=%s\nPlugins=%s/lib/x86_64-linux-gnu/qt6/plugins\nLibraries=%s/lib/x86_64-linux-gnu\n' "$SYS" "$SYS" "$SYS" > build/qt.conf
fi
echo "Built: ./build/photon-paint"
