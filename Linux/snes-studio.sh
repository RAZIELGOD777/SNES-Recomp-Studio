#!/bin/bash
# Starts SNES Recomp Studio on Linux.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
STUDIO="$(dirname "$HERE")"
if [ ! -x "$HERE/electron/electron" ]; then
  zenity --error --text="Run install.sh in the Linux folder first." 2>/dev/null || echo "Run $HERE/install.sh first."
  exit 1
fi
# Chromium sandbox off: some distros block it for apps outside /opt; the Studio only shows its own local page.
exec "$HERE/electron/electron" --no-sandbox "$STUDIO/SNES Recomp Studio/resources/app" "$@"
