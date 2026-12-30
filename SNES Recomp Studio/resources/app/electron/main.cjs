// SNES Recomp Studio: Electron main process. Starts the backend and opens the UI.
const { app, BrowserWindow, shell, dialog } = require("electron");
const path = require("node:path");
const { pathToFileURL } = require("node:url");

// the Studio folder: next to the exe on Windows; on Linux the shared Electron lives elsewhere
process.env.SNESRS_ROOT = process.env.SNESRS_ROOT || (process.platform === "win32" ? path.dirname(app.getPath("exe")) : path.resolve(__dirname, "..", "..", ".."));
let serverInfo = null;
async function createWindow() {
  if (!serverInfo) {
    const { startServer } = await import(pathToFileURL(path.join(__dirname, "..", "server", "index.js")).href);
    serverInfo = await startServer({ port: 0, host: "127.0.0.1" });
  }
  const win = new BrowserWindow({
    width: 1240, height: 820, minWidth: 940, minHeight: 600,
    title: "SNES Recomp Studio", backgroundColor: "#0d090c", autoHideMenuBar: true, show: false,
    webPreferences: { contextIsolation: true, nodeIntegration: false },
  });
  win.webContents.setWindowOpenHandler(({ url }) => { if (url.startsWith("http")) shell.openExternal(url); return { action: "deny" }; });
  win.once("ready-to-show", () => win.show());
  win.loadURL(`http://127.0.0.1:${serverInfo.port}/`);
}
app.whenReady().then(() => createWindow().catch((err) => { dialog.showErrorBox("SNES Recomp Studio failed to start", String(err && err.stack ? err.stack : err)); app.quit(); }));
app.on("window-all-closed", () => app.quit());

