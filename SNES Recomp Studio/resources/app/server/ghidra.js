// Recomp Studios: Ghidra support (shared by the NES, SNES and PS2 studios).
// findGhidra() locates Ghidra 12+ and a JDK for it; ghidraAnalyze() builds a Ghidra
// project for a game (<project>/ghidra/game.gpr) with decompiled C in
// <project>/ghidra/decomp; ghidraOpen() opens that project in Ghidra's window.
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const WIN = process.platform === "win32";

/** { dir, headless, gui, env, version, languages:Set } or null. N64RS_GHIDRA overrides the search. */
export function findGhidra() {
  const home = os.homedir();
  const dirs = [];
  if (process.env.N64RS_GHIDRA) dirs.push(process.env.N64RS_GHIDRA);
  const studioTools = path.resolve(HERE, "..", "..", "..", "..", "Tools");
  for (const base of [studioTools, path.join(home, ".local", "opt"), "/opt", "C:\\Program Files"]) {
    try { for (const n of fs.readdirSync(base).filter((n) => /^ghidra/i.test(n)).sort().reverse()) dirs.push(path.join(base, n)); } catch {}
  }
  const exe = WIN ? "analyzeHeadless.bat" : "analyzeHeadless";
  const dir = dirs.find((d) => fs.existsSync(path.join(d, "support", exe)));
  if (!dir) return null;
  const env = { ...process.env };
  for (const base of [studioTools, path.join(home, ".local", "opt")]) {
    try {
      const jdk = fs.readdirSync(base).filter((n) => /^jdk-?\d/i.test(n)).sort().reverse()[0];
      if (jdk && fs.existsSync(path.join(base, jdk, "bin", WIN ? "java.exe" : "java"))) {
        env.JAVA_HOME = path.join(base, jdk);
        env.PATH = path.join(base, jdk, "bin") + path.delimiter + (env.PATH || "");
        break;
      }
    } catch {}
  }
  let version = "";
  try { version = (fs.readFileSync(path.join(dir, "Ghidra", "application.properties"), "utf8").match(/application\.version=(.*)/) || [])[1] || ""; } catch {}
  // the CPUs it knows (processors, and extensions installed in it or for this user)
  const languages = new Set();
  const scan = (d, depth = 0) => {
    let list = [];
    try { list = fs.readdirSync(d, { withFileTypes: true }); } catch { return; }
    for (const e of list) {
      const f = path.join(d, e.name);
      if (e.isDirectory() && depth < 6) scan(f, depth + 1);
      else if (e.name.endsWith(".ldefs")) try { for (const m of fs.readFileSync(f, "utf8").matchAll(/<language[^>]*\bid="([^"]+)"/g)) languages.add(m[1]); } catch {}
    }
  };
  scan(path.join(dir, "Ghidra", "Processors"));
  scan(path.join(dir, "Ghidra", "Extensions"));
  try { for (const v of fs.readdirSync(path.join(home, ".config", "ghidra"))) scan(path.join(home, ".config", "ghidra", v, "Extensions")); } catch {}
  return { dir, headless: path.join(dir, "support", exe), gui: path.join(dir, WIN ? "ghidraRun.bat" : "ghidraRun"), env, version, languages };
}

/** For the UI: { found, version, dir, cpus: {name: bool} }. */
export function ghidraStatus(cpus = {}) {
  const g = findGhidra();
  if (!g) return { found: false };
  const has = {};
  for (const [k, id] of Object.entries(cpus)) has[k] = g.languages.has(id);
  return { found: true, version: g.version, dir: g.dir, cpus: has };
}

export const gprPath = (projectDir) => path.join(projectDir, "ghidra", "game.gpr");

/**
 * Build the Ghidra project. opts: { log(text, kind), track(child), projectDir, image,
 * language, cspec, loader ("BinaryLoader" or null for Ghidra's own, e.g. ELF), blocks,
 * entries, labels, decompile (bool) }. Resolves to the function list.
 */
export async function ghidraAnalyze(opts) {
  const g = findGhidra();
  if (!g) throw new Error("Ghidra was not found. Install Ghidra 12 or newer (ghidra-sre.org) in ~/.local/opt or the Studio's Tools folder, then run this again.");
  if (!g.languages.has(opts.language)) throw new Error(`This Ghidra has no ${opts.language} processor (${opts.missingHint || "install the extension for it"}).`);
  const gdir = path.join(opts.projectDir, "ghidra");
  fs.rmSync(gdir, { recursive: true, force: true });
  fs.mkdirSync(gdir, { recursive: true });
  const outFile = path.join(gdir, "functions.json");
  const decompDir = path.join(gdir, "decomp");
  const inFile = path.join(gdir, "studio_in.json");
  fs.writeFileSync(inFile, JSON.stringify({ blocks: opts.blocks || [], entries: opts.entries || [], labels: opts.labels || [], out: outFile, decomp: opts.decompile === false ? null : decompDir }));
  // Ghidra refuses project folders under a dot-folder (~/.cache...): go through a link
  let gproj = gdir;
  if (path.resolve(gdir).split(path.sep).some((e) => e.startsWith("."))) {
    gproj = path.join(os.tmpdir(), `studio-ghidra-${Buffer.from(gdir).toString("hex").slice(-24)}`);
    try { fs.rmSync(gproj, { force: true }); } catch {}
    try { fs.symlinkSync(gdir, gproj, "dir"); } catch {}
  }
  const args = [gproj, "game", "-import", opts.image, "-processor", opts.language, "-cspec", opts.cspec || "default"];
  if (opts.loader) args.push("-loader", opts.loader);
  args.push("-noanalysis", "-scriptPath", path.join(HERE, "ghidra"), "-postScript", "StudioGhidra.java", inFile);
  const log = opts.log || (() => {});
  log(`Ghidra ${g.version}: building the project (${opts.language})...`, "cmd");
  const code = await new Promise((resolve) => {
    const child = spawn(g.headless, args, { env: g.env, windowsHide: true });
    if (opts.track) opts.track(child);
    const keep = (c) => String(c).split(/\r?\n/).forEach((l) => {
      if (/STUDIO:/.test(l)) log(l.replace(/^.*STUDIO:\s*/, "Ghidra: ").replace(/\s*\(GhidraScript\)\s*$/, ""), "out");
      else if (/Exception|SEVERE|ERROR REPORT|Import failed/.test(l) && !/Pcode error|^\s*WARN|DecompileCallback/.test(l)) log(l.trim(), "stderr");
    });
    child.stdout.on("data", keep);
    child.stderr.on("data", keep);
    child.on("error", (e) => { log(String(e.message || e), "stderr"); resolve(1); });
    child.on("close", (c) => resolve(c ?? 1));
  });
  if (code !== 0 || !fs.existsSync(outFile)) throw new Error(`Ghidra stopped (exit ${code}).`);
  log(`Ghidra project: ${gprPath(opts.projectDir)} (Open in Ghidra), decompiled C: ${decompDir}`, "out");
  return JSON.parse(fs.readFileSync(outFile, "utf8"));
}

/** Open the game's Ghidra project in Ghidra's own window. */
export function ghidraOpen(projectDir) {
  const g = findGhidra();
  if (!g) throw new Error("Ghidra was not found.");
  const gpr = gprPath(projectDir);
  if (!fs.existsSync(gpr)) throw new Error("No Ghidra project yet: run the Ghidra step first.");
  const c = spawn(g.gui, [gpr], { env: g.env, detached: true, stdio: "ignore", windowsHide: false });
  c.unref();
  return gpr;
}
