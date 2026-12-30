# Blood Moon Edition

The Studio loads the compiled Blood module directly from dist/index.html. Start the app as usual. No compiler, CDN or extra service is required to use this menu.

- Use Add SNES ROM or paste a local file path, then press Enter.
- Focus a cartridge and use Up or Down to move through the list. Press Enter to select.
- The menu locks build actions during a running job or game. Stop remains available.
- The original Electron window, JavaScript server, recompiler and C runtime remain in place.

## Rebuild the menu

From this directory, with Blood 0.0.28, Clang 19, wasm-ld 19 and Node on PATH, run

    node build.mjs
    node test.mjs

Commit the regenerated dist/index.html together with main.blood. Blood handles the action availability matrix, keyboard navigation, stage state and indexed landscape pixels. The browser handles DOM rendering, palette, file selection and HTTP requests. Keep actionIds in the same order as the ABI in main.blood.
