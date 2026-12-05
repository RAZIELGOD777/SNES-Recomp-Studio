# SNES Recomp Studio

A desktop app that turns a SNES game **you own** (your own ROM dump) into a native Windows or Linux program: it translates the game's 65816 code to C and builds it with a runtime (PPU, sound, controllers, save RAM) that also covers enhancement chips: Super FX, SA-1, Cx4, DSP-1/2/4, S-DD1, OBC-1 and ST010.

**No games or ROMs are included.** Please don't share ROMs or games built with this.

## Install
Download the Windows or Linux package from **Releases**, or on Linux use this source:
- **Linux:** `bash Linux/install.sh` once (installs a C compiler, CMake and SDL2, and downloads Electron), then `bash Linux/snes-studio.sh`
- **Windows:** unzip the release and run `SNES Recomp Studio.exe` (building games needs Visual Studio 2022 with "Desktop development with C++", free Community edition)

Add your ROM, press Build, then Play. Built games appear in the project's folder.

## Licence
GPL-3.0 (`LICENSE`), except five chip files under the Snes9x licence (`LICENSE-Snes9x.txt`): free for non-commercial use only. See `NOTICES.md`.

Not affiliated with Nintendo. Third-party parts keep their own licences.
