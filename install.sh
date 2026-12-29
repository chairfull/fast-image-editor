#!/bin/sh
set -e
cd "$(dirname "$0")"
# Install only missing deps (Debian/Ubuntu/Kubuntu).
need=""
for pkg in cmake ninja-build g++ qt6-base-dev libqt6opengl6-dev libzstd-dev; do
  dpkg -s "$pkg" >/dev/null 2>&1 || need="$need $pkg"
done
if [ -n "$need" ]; then
  echo "Installing:$need"
  sudo apt-get update -qq
  sudo apt-get install -y $need
fi
./build.sh
mkdir -p "$HOME/.local/bin" "$HOME/.local/share/applications" "$HOME/.local/share/mime/packages"
ln -sf "$PWD/build/photon-paint" "$HOME/.local/bin/photon-paint"
cp packaging/photon-paint.desktop "$HOME/.local/share/applications/"
cp packaging/photon-paint.xml "$HOME/.local/share/mime/packages/"
command -v update-mime-database >/dev/null && update-mime-database "$HOME/.local/share/mime" || true
echo "Installed: ~/.local/bin/photon-paint"
