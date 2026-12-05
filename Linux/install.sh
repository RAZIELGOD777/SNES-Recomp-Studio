#!/bin/bash
# Recomp Studios for Linux (made for CachyOS; also Arch, Ubuntu, Fedora): one-time setup.
# Installs the build tools, downloads Electron (the app window), and adds menu entries.
set -e
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
STUDIO="$(dirname "$HERE")"
ELECTRON_VERSION=44.2.0

echo "== Installing build tools (asks for your password) =="
if command -v pacman >/dev/null; then
  # CachyOS / Arch / Manjaro / EndeavourOS
  sudo pacman -Syu --needed --noconfirm base-devel cmake ninja clang pkgconf nodejs python git curl unzip zenity xdg-utils
  # N64 games: GTK (file dialogs), X11 and Vulkan for the RT64 renderer
  sudo pacman -S --needed --noconfirm gtk3 libx11 libxrandr vulkan-icd-loader
  # Arch ships SDL2 as "sdl2-compat" (SDL2 running on SDL3); older systems still have "sdl2"
  sudo pacman -S --needed --noconfirm sdl2-compat 2>/dev/null || sudo pacman -S --needed --noconfirm sdl2
elif command -v apt >/dev/null; then
  # Ubuntu / Debian / Mint / Pop!_OS
  sudo apt update
  sudo apt install -y build-essential cmake ninja-build clang pkg-config libsdl2-dev nodejs python3 python3-venv git curl unzip zenity xdg-utils
  sudo apt install -y libgtk-3-dev libx11-dev libxrandr-dev libvulkan1
elif command -v dnf >/dev/null; then
  # Fedora / Nobara
  sudo dnf install -y gcc gcc-c++ make cmake ninja-build clang pkgconf-pkg-config SDL2-devel nodejs python3 git curl unzip zenity xdg-utils
  sudo dnf install -y gtk3-devel libX11-devel libXrandr-devel vulkan-loader
else
  echo "Unknown Linux: install clang, cmake, ninja, pkg-config, SDL2, GTK3, X11 and Xrandr (development files), Python with venv, curl, unzip and zenity yourself, then run this again."
fi

echo "== Downloading the app window (Electron $ELECTRON_VERSION) =="
if [ ! -x "$HERE/electron/electron" ]; then
  tmp="$(mktemp -d)"
  curl -L --fail -o "$tmp/electron.zip" \
    "https://github.com/electron/electron/releases/download/v$ELECTRON_VERSION/electron-v$ELECTRON_VERSION-linux-x64.zip"
  mkdir -p "$HERE/electron"
  unzip -qo "$tmp/electron.zip" -d "$HERE/electron"
  rm -rf "$tmp"
fi

chmod +x "$HERE"/*.sh

echo "== Adding the Studios to your app menu =="
apps="$HOME/.local/share/applications"
mkdir -p "$apps"
add_entry() { # id, name, launcher, icon
  cat > "$apps/$1.desktop" <<DESK
[Desktop Entry]
Type=Application
Name=$2
Exec=bash "$HERE/$3"
Icon=$4
Terminal=false
Categories=Development;Game;
DESK
}
[ -f "$STUDIO/resources/app/package.json" ] && add_entry n64-recomp-studio "N64 Recomp Studio (+PS1)" n64-studio.sh applications-games
[ -d "$STUDIO/NES Recomp Studio" ] && add_entry nes-recomp-studio "NES Recomp Studio" nes-studio.sh applications-games
[ -d "$STUDIO/SNES Recomp Studio" ] && add_entry snes-recomp-studio "SNES Recomp Studio" snes-studio.sh applications-games
[ -d "$STUDIO/PS2 Recomp Studio" ] && add_entry ps2-recomp-studio "PS2 Recomp Studio" ps2-studio.sh applications-games
update-desktop-database "$apps" 2>/dev/null || true

echo
echo "Done. Open the Studios from your app menu, or run:"
[ -f "$STUDIO/resources/app/package.json" ] && echo "  $HERE/n64-studio.sh   (N64 and PS1)"
[ -d "$STUDIO/NES Recomp Studio" ] && echo "  $HERE/nes-studio.sh"
[ -d "$STUDIO/SNES Recomp Studio" ] && echo "  $HERE/snes-studio.sh"
[ -d "$STUDIO/PS2 Recomp Studio" ] && echo "  $HERE/ps2-studio.sh"
[ -f "$STUDIO/resources/app/package.json" ] && echo "PS1: put your BIOS at ~/bios/SCPH1001.BIN or set its path in the PS1 panel."
exit 0
