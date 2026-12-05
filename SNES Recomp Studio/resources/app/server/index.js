// SNES Recomp Studio: backend. Serves the UI and runs the pipeline
// (read ROM -> recompile 6502 -> build exe -> play / learn).
import http from "node:http";
import fs from "node:fs";
import path from "node:path";
import { spawn, execFile } from "node:child_process";
import { fileURLToPath } from "node:url";
import { ghidraAnalyze, ghidraOpen, ghidraStatus } from "./ghidra.js";

const IS_WIN = process.platform === "win32";
const EXE = IS_WIN ? ".exe" : "";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const APP = path.join(HERE, "..");
const ROOT = process.env.SNESRS_ROOT || path.join(APP, "..", "..");
const PROJECTS = path.join(ROOT, "Projects");
const RUNTIME = path.join(APP, "runtime");
const RECOMP = path.join(APP, "recomp", "snesrecomp.mjs");
const SDL2 = path.join(APP, "sdl2");
fs.mkdirSync(PROJECTS, { recursive: true });

const CHIPS = { 0x03: "DSP", 0x04: "DSP", 0x05: "DSP", 0x13: "Super FX", 0x14: "Super FX", 0x15: "Super FX", 0x1a: "Super FX", 0x34: "SA-1", 0x35: "SA-1", 0x43: "S-DD1", 0x45: "S-DD1", 0x55: "S-RTC", 0xe3: "Super Game Boy", 0xf3: "Cx4", 0xf5: "SPC7110", 0xf9: "SPC7110", 0xf6: "ST010" };

// ------------------------------------------------------------ projects --
function readHeader(buf) {
  if (buf.length % 1024 === 512) buf = buf.subarray(512);
  if (buf.length < 0x8000) throw new Error("This file is too small to be a SNES ROM.");
  const score = (at, want) => {
    if (at + 0x40 > buf.length) return -100;
    const h = buf.subarray(at, at + 0x40);
    let sc = 0;
    const reset = h[0x3c] | (h[0x3d] << 8);
    if ((((h[0x1e] | (h[0x1f] << 8)) + (h[0x1c] | (h[0x1d] << 8))) & 0xffff) === 0xffff) sc += 4;
    if ((h[0x15] & ~0x10) === want) sc += 3;
    if (reset < 0x8000) return -100;
    for (let i = 0; i < 21; i++) if (h[i] < 0x20 || h[i] > 0x7e) { sc -= 1; break; }
    return sc + 1;
  };
  const lo = score(0x7fc0, 0x20), hi = score(0xffc0, 0x21), ex = score(0x40ffc0, 0x25);
  let at = 0x7fc0, mapping = "LoROM";
  if (ex > lo && ex > hi && ex >= 4) { at = 0x40ffc0; mapping = "ExHiROM"; }
  else if (hi > lo) { at = 0xffc0; mapping = "HiROM"; }
  if (Math.max(lo, hi, ex) < 1) throw new Error("No SNES header found: this does not look like a SNES ROM (.sfc / .smc).");
  const h = buf.subarray(at, at + 0x40);
  const name = buf.toString("latin1", at, at + 21).replace(/[^\x20-\x7e]/g, "").trim();
  const chip = h[0x16];
  const ramKB = h[0x18] && h[0x18] <= 8 ? (1 << h[0x18]) : 0;
  const chipName = chip > 0x02 ? CHIPS[chip] || (chip >= 0x13 && chip <= 0x1a ? "Super FX" : (chip & 0xf0) === 0x30 ? "SA-1" : "a special chip") : null;
  return { name, mapping, romKB: Math.round(buf.length / 1024), sramKB: ramKB, fast: !!(h[0x15] & 0x10), pal: h[0x19] >= 2 && h[0x19] <= 12, chip: chipName, supported: !chipName };
}
const fnv = (buf) => { let h = 0x811c9dc5; for (const b of buf) { h ^= b; h = Math.imul(h, 16777619) >>> 0; } return h.toString(16).toUpperCase().padStart(8, "0"); };
const safe = (s) => s.replace(/[^A-Za-z0-9 _-]+/g, " ").trim().replace(/\s+/g, "_").slice(0, 40) || "Game";

function projDir(id) {
  const d = path.join(PROJECTS, path.basename(String(id)));
  if (!fs.existsSync(path.join(d, "project.json"))) throw new Error("No such project.");
  return d;
}
function loadProject(id) {
  const d = projDir(id);
  const p = JSON.parse(fs.readFileSync(path.join(d, "project.json"), "utf8"));
  p.id = path.basename(d);
  p.dir = d;
  const exe = path.join(d, "native_pc", `${safe(p.title)}${EXE}`);
  p.exe = fs.existsSync(exe) ? exe : null;
  p.learned = countLines(path.join(d, "misses.txt"));
  p.ghidraProject = fs.existsSync(path.join(d, "ghidra", "game.gpr"));
  p.steps = p.steps || {};
  return p;
}
const saveProject = (p) => { const { id, dir, exe, learned, ghidraProject, ...rest } = p; fs.writeFileSync(path.join(p.dir, "project.json"), JSON.stringify(rest, null, 2)); };
function countLines(f) {
  try { return fs.readFileSync(f, "utf8").split(/\r?\n/).filter((l) => /^0x/.test(l)).length; } catch { return 0; }
}
function listProjects() {
  return fs.readdirSync(PROJECTS, { withFileTypes: true }).filter((e) => e.isDirectory() && fs.existsSync(path.join(PROJECTS, e.name, "project.json")))
    .map((e) => { try { return loadProject(e.name); } catch { return null; } }).filter(Boolean)
    .sort((a, b) => (b.updated || 0) - (a.updated || 0));
}
function addRom(romPath) {
  romPath = String(romPath || "").trim().replace(/^"|"$/g, "");
  if (!romPath || !fs.existsSync(romPath)) throw new Error("ROM file not found.");
  const st = fs.statSync(romPath);
  if (st.isDirectory()) {
    // a project folder pasted in: just open it
    if (fs.existsSync(path.join(romPath, "project.json"))) return loadProject(path.basename(romPath));
    throw new Error("That is a folder, not a .sfc/.smc file.");
  }
  const buf = fs.readFileSync(romPath);
  const info = readHeader(buf);
  const title = path.basename(romPath).replace(/\.[^.]+$/, "").replace(/\s*[\[(].*?[\])]\s*/g, " ").trim() || "Game";
  const id = `${safe(title)}_${fnv(buf)}`;
  const d = path.join(PROJECTS, id);
  fs.mkdirSync(d, { recursive: true });
  fs.writeFileSync(path.join(d, "game.sfc"), buf);
  if (!fs.existsSync(path.join(d, "project.json"))) {
    fs.writeFileSync(path.join(d, "project.json"), JSON.stringify({ title, source: romPath, info, created: Date.now(), updated: Date.now(), steps: {} }, null, 2));
  }
  return loadProject(id);
}

// ---------------------------------------------------------------- jobs --
const jobs = new Map();
let jobSeq = 0;
function newJob(project, step) {
  const job = { id: ++jobSeq, project, step, status: "running", lines: [], started: Date.now(), child: null };
  jobs.set(job.id, job);
  if (jobs.size > 30) jobs.delete(Math.min(...jobs.keys()));
  return job;
}
function log(job, text, kind = "out") {
  for (const l of String(text).split(/\r?\n/)) if (l.length) job.lines.push({ k: kind, t: l });
  if (job.lines.length > 6000) job.lines.splice(0, job.lines.length - 6000);
}
function runCmd(job, cmd, args, opts = {}) {
  return new Promise((resolve) => {
    if (!opts.quiet) log(job, `> ${path.basename(cmd)} ${args.map((a) => (/\s/.test(a) ? `"${a}"` : a)).join(" ")}`, "cmd");
    let child;
    try {
      child = spawn(cmd, args, { cwd: opts.cwd, env: { ...process.env, ...(opts.env || {}) }, windowsHide: true });
    } catch (e) { log(job, String(e.message), "stderr"); return resolve(-1); }
    job.child = child;
    child.stdout.on("data", (d) => !opts.silent && log(job, d.toString(), "out"));
    child.stderr.on("data", (d) => !opts.silent && log(job, d.toString(), "stderr"));
    child.on("error", (e) => { log(job, e.message, "stderr"); resolve(-1); });
    child.on("close", (code) => { job.child = null; resolve(code ?? -1); });
  });
}
const nodeCmd = () => ({ cmd: process.execPath, env: { ELECTRON_RUN_AS_NODE: "1" } });

function which(name) {
  return new Promise((resolve) => execFile(process.platform === "win32" ? "where" : "which", [name], { windowsHide: true }, (err, out) => resolve(err ? null : String(out).split(/\r?\n/)[0].trim() || null)));
}
function hasSdl2Linux() {
  return new Promise((resolve) => execFile("pkg-config", ["--exists", "sdl2"], (e) => resolve(!e)));
}
async function findVS() {
  if (!IS_WIN) {
    const cc = (await which("cc")) || (await which("gcc")) || (await which("clang"));
    const cmake = await which("cmake");
    const ninja = await which("ninja");
    return cc ? { gen: ninja ? "Ninja" : "Unix Makefiles", cmake, cc, linux: true } : null;
  }
  const vswhere = "C:\\Program Files (x86)\\Microsoft Visual Studio\\Installer\\vswhere.exe";
  if (!fs.existsSync(vswhere)) return null;
  const out = await new Promise((r) => execFile(vswhere, ["-all", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-format", "json", "-utf8"], { windowsHide: true }, (e, o) => r(String(o || "[]"))));
  let arr = [];
  try { arr = JSON.parse(out); } catch {}
  const list = arr.map((v) => {
    const major = parseInt(String(v.installationVersion).split(".")[0], 10);
    const gen = major === 17 ? "Visual Studio 17 2022" : major === 16 ? "Visual Studio 16 2019" : major >= 18 ? `Visual Studio ${major} ${2026 + (major - 18)}` : null;
    const cmake = path.join(v.installationPath, "Common7", "IDE", "CommonExtensions", "Microsoft", "CMake", "CMake", "bin", "cmake.exe");
    return { path: v.installationPath, major, gen, cmake: fs.existsSync(cmake) ? cmake : null };
  }).filter((v) => v.gen).sort((a, b) => b.major - a.major);
  return list[0] || null;
}

// --------------------------------------------------------------- steps --
const exeName = (p) => `${safe(p.title)}${EXE}`;
const nativeDir = (p) => path.join(p.dir, "native_pc");

/** Fold the "code run by the interpreter" list a play left behind into the project's list. */
function mergeMisses(p, job) {
  const into = path.join(p.dir, "misses.txt");
  const have = new Map();
  const read = (f) => { try { for (const l of fs.readFileSync(f, "utf8").split(/\r?\n/)) { const m = l.match(/^0x([0-9A-F]+)/i); if (m) have.set(m[1].toUpperCase(), 1); } } catch {} };
  read(into);
  const before = have.size;
  const f = path.join(nativeDir(p), "snesrs_misses.txt");
  if (fs.existsSync(f)) read(f);
  const added = have.size - before;
  if (added) {
    fs.writeFileSync(into, "# learned code starts: address | m<<24 | x<<25 | e<<26\n" + [...have.keys()].map((k) => `0x${k}`).join("\n") + "\n");
    if (job) log(job, `Learned ${added} new code start(s) from playing (${have.size} in all).`, "ui");
  }
  return added;
}

async function stepRecompile(job, p) {
  mergeMisses(p, job);
  const { cmd, env } = nodeCmd();
  const gen = path.join(p.dir, "gen");
  const args = [RECOMP, path.join(p.dir, "game.sfc"), gen, "--title", p.title, "--report", path.join(p.dir, "recomp_report.json")];
  if (fs.existsSync(path.join(p.dir, "misses.txt"))) args.push("--misses", path.join(p.dir, "misses.txt"));
  const code = await runCmd(job, cmd, args, { env });
  if (code !== 0) throw new Error("The recompiler failed (see the log).");
  try { p.report = JSON.parse(fs.readFileSync(path.join(p.dir, "recomp_report.json"), "utf8")); } catch {}
}

function writeCMake(p) {
  const src = path.join(p.dir, "native");
  fs.mkdirSync(src, { recursive: true });
  const fwd = (s) => s.replace(/\\/g, "/");
  const target = safe(p.title);
  fs.writeFileSync(path.join(src, "CMakeLists.txt"), `# Generated by SNES Recomp Studio
cmake_minimum_required(VERSION 3.16)
project(${target} C)
if(WIN32)
  set(SDL2_DIR "${fwd(path.join(SDL2, "cmake"))}")
endif()
find_package(SDL2 REQUIRED)
file(GLOB RT "${fwd(RUNTIME)}/*.c")
file(GLOB GEN "${fwd(path.join(p.dir, "gen"))}/*.c")
add_executable(${target} WIN32 \${RT} \${GEN})
target_include_directories(${target} PRIVATE "${fwd(RUNTIME)}")
if(MSVC)
  target_compile_options(${target} PRIVATE /O2 /W1 /bigobj /wd4244 /wd4018 /wd4146)
else()
  target_compile_options(${target} PRIVATE -O2 -w)
endif()
if(TARGET SDL2::SDL2main)
  target_link_libraries(${target} PRIVATE SDL2::SDL2main)
endif()
if(TARGET SDL2::SDL2)
  target_link_libraries(${target} PRIVATE SDL2::SDL2)
else()
  target_include_directories(${target} PRIVATE \${SDL2_INCLUDE_DIRS})
  target_link_libraries(${target} PRIVATE \${SDL2_LIBRARIES})
endif()
if(NOT WIN32)
  target_link_libraries(${target} PRIVATE m)
endif()
`);
  return src;
}

async function stepBuild(job, p) {
  if (!fs.existsSync(path.join(p.dir, "gen", "blocks_index.c"))) await stepRecompile(job, p);
  const vs = await findVS();
  if (!vs) throw new Error(IS_WIN ? "Visual Studio with C++ tools was not found. Install 'Desktop development with C++' (Visual Studio 2022 Community is free), then build again." : "No C compiler found. Run: sudo apt install build-essential cmake ninja-build libsdl2-dev");
  const cmake = (await which("cmake")) || vs.cmake;
  if (!cmake) throw new Error(IS_WIN ? "CMake was not found (it comes with Visual Studio's C++ tools)." : "CMake was not found. Run: sudo apt install cmake");
  log(job, `Compiler: ${vs.gen}`, "ui");
  const src = writeCMake(p);
  const build = path.join(p.dir, "build");
  if (fs.existsSync(path.join(build, "CMakeCache.txt"))) {
    const cache = fs.readFileSync(path.join(build, "CMakeCache.txt"), "utf8");
    if (!cache.includes(vs.gen)) fs.renameSync(build, `${build}_old_${Date.now()}`);
  }
  let code = await runCmd(job, cmake, vs.linux ? ["-S", src, "-B", build, "-G", vs.gen, "-DCMAKE_BUILD_TYPE=Release"] : ["-S", src, "-B", build, "-G", vs.gen, "-A", "x64"]);
  if (code !== 0) throw new Error("CMake configure failed (see the log).");
  code = await runCmd(job, cmake, vs.linux ? ["--build", build, "--config", "Release", "--parallel"] : ["--build", build, "--config", "Release", "--", "/m", "/v:minimal"]);
  if (code !== 0) throw new Error("The build failed (see the log).");
  const built = vs.linux ? path.join(build, safe(p.title)) : path.join(build, "Release", `${safe(p.title)}.exe`);
  if (!fs.existsSync(built)) throw new Error("The build finished but the exe is missing.");
  const out = nativeDir(p);
  fs.mkdirSync(out, { recursive: true });
  killGame(p);
  fs.copyFileSync(built, path.join(out, exeName(p)));
  if (IS_WIN) fs.copyFileSync(path.join(SDL2, "lib", "x64", "SDL2.dll"), path.join(out, "SDL2.dll"));
  else try { fs.chmodSync(path.join(out, exeName(p)), 0o755); } catch {}
  fs.copyFileSync(path.join(p.dir, "game.sfc"), path.join(out, "game.sfc"));
  fs.writeFileSync(path.join(out, "CONTROLS.txt"), "Keyboard: arrows = D-pad, X = A, Z = B, S = X, A = Y, Q = L, W = R, Enter = Start, Right Shift/Tab = Select\nF11 or Alt+Enter = fullscreen, F5 = reset. Xbox/PlayStation pads work too.\n");
  log(job, `Built ${path.join(out, exeName(p))}`, "ui");
}

const running = new Map(); // project id -> child
function killGame(p) {
  const c = running.get(p.id);
  if (c) { try { c.kill(); } catch {} running.delete(p.id); }
}

async function stepPlay(job, p) {
  if (!p.exe) await stepBuild(job, (p = loadProject(p.id)));
  p = loadProject(p.id);
  killGame(p);
  const child = spawn(p.exe, [], { cwd: nativeDir(p), detached: false, windowsHide: false });
  running.set(p.id, child);
  log(job, `Started ${exeName(p)}. When you close the game, any code it had to interpret is remembered for the next rebuild.`, "ui");
  child.on("close", () => {
    running.delete(p.id);
    const added = mergeMisses(loadProject(p.id), null);
    const q = loadProject(p.id);
    q.lastPlayNew = added;
    saveProject(q);
  });
}

/** Run the game headless with scripted button presses to find code, then rebuild. */
async function stepExplore(job, p) {
  if (!p.exe) await stepBuild(job, p);
  p = loadProject(p.id);
  const scripts = [];
  const press = (frames, every, btn, hold = 6) => { const parts = []; for (let f = every; f < frames; f += every) { parts.push(`${f}:${btn}`, `${f + hold}:00`); } return parts.join(","); };
  scripts.push({ name: "idle (attract mode)", frames: 2400, input: "" });
  scripts.push({ name: "press Start", frames: 3600, input: press(3600, 90, "1000") });
  scripts.push({ name: "Start + A + B", frames: 3600, input: press(3600, 45, "9080") });
  // walk right while pressing the face buttons now and then
  { const parts = []; for (let f = 60; f < 5400; f += 60) { const b = [0x1000, 0x0180, 0x0100, 0x8100, 0x4200, 0x0880, 0x0480, 0x0040][(f / 60) % 8]; parts.push(`${f}:${b.toString(16)}`, `${f + 30}:100`); } scripts.push({ name: "play around", frames: 5400, input: parts.join(",") }); }
  for (let round = 1; round <= 4; round++) {
    let added = 0;
    for (const s of scripts) {
      try { fs.rmSync(path.join(nativeDir(p), "snesrs_misses.txt"), { force: true }); } catch {}
      log(job, `Round ${round}: ${s.name} (${s.frames} frames)…`, "ui");
      await runCmd(job, p.exe, ["game.sfc"], { cwd: nativeDir(p), env: { SNESRS_HEADLESS: String(s.frames), SNESRS_INPUT: s.input }, quiet: true, silent: true });
      added += mergeMisses(p, job);
    }
    if (!added) { log(job, round === 1 ? "No new code found: everything that ran was already recompiled." : "No more new code found.", "ui"); break; }
    log(job, `Found ${added} new code start(s); recompiling and rebuilding…`, "ui");
    await stepRecompile(job, p);
    await stepBuild(job, p);
    p = loadProject(p.id);
  }
}

async function stepAll(job, p) {
  await stepRecompile(job, p);
  await stepBuild(job, p);
  await stepExplore(job, loadProject(p.id));
  // the Ghidra option: a Ghidra project + decompiled C with the PC version
  if (loadProject(p.id).options?.ghidra) await stepGhidra(job, loadProject(p.id));
}

async function stepForget(job, p) {
  const f = path.join(p.dir, "misses.txt");
  if (fs.existsSync(f)) fs.renameSync(f, path.join(p.dir, `misses_old_${Date.now()}.txt`));
  log(job, "Learned code starts set aside. The next Recompile uses only what it finds by itself.", "ui");
}

// -------------------------------------------------------------- Ghidra --
// A Ghidra project of the game: 65816 (the ghidra-65816 processor), the ROM where the
// CPU sees it (LoROM / HiROM), WRAM, the PPU/CPU/DMA registers by name, the native and
// emulation vectors, and every learned code start with its M/X/E flags.
const SNES_REGS = (() => {
  const r = {};
  "INIDISP OBSEL OAMADDL OAMADDH OAMDATA BGMODE MOSAIC BG1SC BG2SC BG3SC BG4SC BG12NBA BG34NBA BG1HOFS BG1VOFS BG2HOFS BG2VOFS BG3HOFS BG3VOFS BG4HOFS BG4VOFS VMAIN VMADDL VMADDH VMDATAL VMDATAH M7SEL M7A M7B M7C M7D M7X M7Y CGADD CGDATA W12SEL W34SEL WOBJSEL WH0 WH1 WH2 WH3 WBGLOG WOBJLOG TM TS TMW TSW CGWSEL CGADSUB COLDATA SETINI MPYL MPYM MPYH SLHV RDOAM RDVRAML RDVRAMH RDCGRAM OPHCT OPVCT STAT77 STAT78 APUIO0 APUIO1 APUIO2 APUIO3"
    .split(" ").forEach((n, i) => (r[0x2100 + i] = n));
  Object.assign(r, { 0x2180: "WMDATA", 0x2181: "WMADDL", 0x2182: "WMADDM", 0x2183: "WMADDH", 0x4016: "JOYSER0", 0x4017: "JOYSER1" });
  "NMITIMEN WRIO WRMPYA WRMPYB WRDIVL WRDIVH WRDIVB HTIMEL HTIMEH VTIMEL VTIMEH MDMAEN HDMAEN MEMSEL".split(" ").forEach((n, i) => (r[0x4200 + i] = n));
  "RDNMI TIMEUP HVBJOY RDIO RDDIVL RDDIVH RDMPYL RDMPYH JOY1L JOY1H JOY2L JOY2H JOY3L JOY3H JOY4L JOY4H".split(" ").forEach((n, i) => (r[0x4210 + i] = n));
  for (let c = 0; c < 8; c++) "DMAP BBAD A1TL A1TH A1B DASL DASH DASB A2AL A2AH NLTR".split(" ").forEach((n, i) => (r[0x4300 + c * 16 + i] = n.replace(/^([A-Z]+?)(L|H|B)?$/, (m) => m) + c));
  return r;
})();
async function stepGhidra(job, p) {
  const file = path.join(p.dir, "game.sfc");
  const raw = fs.readFileSync(file);
  const hdr = raw.length % 1024 === 512 ? 512 : 0;
  const size = raw.length - hdr;
  const map = p.info.mapping;
  const blocks = [
    { name: "LowRAM", kind: "ram", addr: 0x000000, size: 0x2000 },
    { name: "PPU", kind: "io", addr: 0x002100, size: 0x100 },
    { name: "JOYSER", kind: "io", addr: 0x004016, size: 2 },
    { name: "CPU_IO", kind: "io", addr: 0x004200, size: 0x20 },
    { name: "DMA", kind: "io", addr: 0x004300, size: 0x80 },
    { name: "WRAM", kind: "ram", addr: 0x7e0000, size: 0x20000 },
  ];
  let vecOff; // file offset of 00:FFxx
  if (map === "LoROM") {
    for (let b = 0; b * 0x8000 < size && b < 0x7e; b++) blocks.push({ name: `bank_${b.toString(16).toUpperCase().padStart(2, "0")}`, kind: "rom", offset: hdr + b * 0x8000, addr: (b << 16) | 0x8000, size: Math.min(0x8000, size - b * 0x8000) });
    if (p.info.sramKB) blocks.push({ name: "SRAM", kind: "ram", addr: 0x700000, size: Math.min(0x8000, p.info.sramKB * 1024) });
    vecOff = hdr + 0x7f00;
  } else {
    const base = map === "ExHiROM" ? 0x400000 : 0;
    const hi = Math.min(size - base, 0x400000);
    for (let b = 0; b * 0x10000 < hi; b++) blocks.push({ name: `bank_${(0xc0 + b).toString(16).toUpperCase()}`, kind: "rom", offset: hdr + base + b * 0x10000, addr: (0xc0 + b) << 16, size: Math.min(0x10000, hi - b * 0x10000) });
    // banks 00-3F see the upper half of each 64 KB bank (the vectors are in bank 00)
    for (let b = 0; b < 0x40 && b * 0x10000 + 0x8000 < hi; b++) blocks.push({ name: `bank_${b.toString(16).toUpperCase().padStart(2, "0")}`, kind: "rom", offset: hdr + base + b * 0x10000 + 0x8000, addr: (b << 16) | 0x8000, size: 0x8000 });
    if (p.info.sramKB) blocks.push({ name: "SRAM", kind: "ram", addr: 0x306000, size: 0x2000 });
    vecOff = hdr + base + 0xff00;
  }
  const v = (a) => raw.readUInt16LE(vecOff + (a & 0xff));
  const emu = { ctx_MF: 1, ctx_XF: 1, ctx_EF: 1 }, nat = { ctx_MF: 1, ctx_XF: 1, ctx_EF: 0 };
  const entries = [];
  const vec = (a, name, context) => { const t = v(a); if (t >= 0x8000) entries.push({ addr: t, name, context }); };
  vec(0xfffc, "reset", emu); vec(0xffea, "nmi", nat); vec(0xffee, "irq", nat); vec(0xffe4, "cop", nat); vec(0xffe6, "brk", nat); vec(0xfffa, "nmi_emu", emu); vec(0xfffe, "irq_emu", emu);
  try {
    for (const line of fs.readFileSync(path.join(p.dir, "misses.txt"), "utf8").split(/\r?\n/)) {
      const m = line.match(/^0x([0-9A-Fa-f]+)/);
      if (!m) continue;
      const x = parseInt(m[1], 16);
      entries.push({ addr: x & 0xffffff, context: { ctx_MF: (x >>> 24) & 1, ctx_XF: (x >>> 25) & 1, ctx_EF: (x >>> 26) & 1 } });
    }
  } catch {}
  const labels = Object.entries(SNES_REGS).map(([a, n]) => ({ addr: +a, name: n }));
  log(job, `Ghidra: ${map}, ${blocks.filter((b) => b.kind === "rom").length} ROM bank(s), ${entries.length} entry point(s).`, "ui");
  await ghidraAnalyze({ log: (t, k) => log(job, t, k === "out" ? "ui" : k), track: (c) => (job.child = c), projectDir: p.dir, image: file, language: "65816:LE:16:default", loader: "BinaryLoader", blocks, entries, labels,
    missingHint: "the SNES CPU needs the ghidra-65816 processor: github.com/achan1989/ghidra-65816" });
}

const STEPS = { recompile: stepRecompile, build: stepBuild, play: stepPlay, explore: stepExplore, all: stepAll, forget: stepForget, ghidra: stepGhidra };

async function startStep(id, step) {
  const fn = STEPS[step];
  if (!fn) throw new Error("Unknown step.");
  const p = loadProject(id);
  for (const j of jobs.values()) if (j.project === p.id && j.status === "running") throw new Error("Something is already running for this game.");
  const job = newJob(p.id, step);
  (async () => {
    try {
      await fn(job, p);
      job.status = "success";
      const q = loadProject(p.id);
      q.steps[step] = { ok: true, at: Date.now() };
      if (step === "all") for (const s of ["recompile", "build", "explore"]) q.steps[s] = { ok: true, at: Date.now() };
      q.updated = Date.now();
      saveProject(q);
    } catch (e) {
      log(job, e.message || String(e), "stderr");
      job.status = "failed";
      const q = loadProject(p.id);
      q.steps[step] = { ok: false, at: Date.now(), error: e.message };
      saveProject(q);
    }
  })();
  return job;
}

function pickRom() {
  if (!IS_WIN) return pickRomLinux();
  return new Promise((resolve) => {
    const ps = `Add-Type -AssemblyName System.Windows.Forms; $f = New-Object System.Windows.Forms.OpenFileDialog; $f.Filter = 'SNES ROMs (*.sfc;*.smc)|*.sfc;*.smc|All files|*.*'; $f.Title = 'Choose a SNES ROM'; if ($f.ShowDialog() -eq 'OK') { [Console]::Out.Write($f.FileName) }`;
    execFile("powershell", ["-NoProfile", "-STA", "-Command", ps], { windowsHide: true }, (e, out) => resolve(String(out || "").trim() || null));
  });
}

function pickRomLinux() {
  return new Promise((resolve) => {
    execFile("zenity", ["--file-selection", "--title=Choose a ROM", "--file-filter=ROMs | *.sfc *.smc", "--file-filter=All files | *"], (e, out) => {
      if (!e || String(out || "").trim()) return resolve(String(out || "").trim() || null);
      execFile("kdialog", ["--getopenfilename", process.env.HOME || "/", "*.sfc *.smc"], (e2, out2) => resolve(String(out2 || "").trim() || null));
    });
  });
}

// ---------------------------------------------------------------- http --
function send(res, code, body, type = "application/json") {
  res.writeHead(code, { "content-type": type, "cache-control": "no-store" });
  res.end(type === "application/json" ? JSON.stringify(body) : body);
}
const bodyOf = (req) => new Promise((r) => { let s = ""; req.on("data", (d) => (s += d)); req.on("end", () => { try { r(JSON.parse(s || "{}")); } catch { r({}); } }); });

async function handle(req, res) {
  const u = new URL(req.url, "http://x");
  try {
    if (u.pathname === "/" || u.pathname === "/index.html") return send(res, 200, fs.readFileSync(path.join(APP, "dist", "index.html")), "text/html; charset=utf-8");
    if (u.pathname === "/api/projects") return send(res, 200, { root: ROOT, projects: listProjects().map((p) => ({ ...p, running: running.has(p.id), job: [...jobs.values()].filter((j) => j.project === p.id).map((j) => ({ id: j.id, step: j.step, status: j.status })).pop() || null })) });
    if (u.pathname === "/api/tools") { const vs = await findVS(); return send(res, 200, { vs: vs ? vs.gen : null, cmake: !!((await which("cmake")) || (vs && vs.cmake)), sdl2: IS_WIN ? fs.existsSync(path.join(SDL2, "lib", "x64", "SDL2.dll")) : await hasSdl2Linux(), ghidra: ghidraStatus({ cpu: "65816:LE:16:default" }) }); }
    if (req.method === "POST") {
      const b = await bodyOf(req);
      if (u.pathname === "/api/pick") { const f = await pickRom(); if (!f) return send(res, 200, { cancelled: true }); return send(res, 200, { project: addRom(f) }); }
      if (u.pathname === "/api/add") return send(res, 200, { project: addRom(b.path) });
      if (u.pathname === "/api/run") { const j = await startStep(b.id, b.step); return send(res, 200, { job: j.id }); }
      if (u.pathname === "/api/stop") { const p = loadProject(b.id); killGame(p); for (const j of jobs.values()) if (j.project === p.id && j.child) try { j.child.kill(); } catch {} return send(res, 200, { ok: true }); }
      if (u.pathname === "/api/open") { const p = loadProject(b.id); const d = b.what === "exe" && fs.existsSync(nativeDir(p)) ? nativeDir(p) : b.what === "ghidra" && fs.existsSync(path.join(p.dir, "ghidra", "decomp")) ? path.join(p.dir, "ghidra", "decomp") : p.dir; spawn(IS_WIN ? "explorer" : "xdg-open", [d], { detached: true, stdio: "ignore" }).unref(); return send(res, 200, { ok: true }); }
      if (u.pathname === "/api/options") { const p = loadProject(b.id); p.options = { ...(p.options || {}), ...(b.options || {}) }; saveProject(p); return send(res, 200, { project: loadProject(b.id) }); }
      if (u.pathname === "/api/ghidra-open") { const p = loadProject(b.id); return send(res, 200, { gpr: ghidraOpen(p.dir) }); }
      if (u.pathname === "/api/rename") { const p = loadProject(b.id); const t = String(b.title || "").trim(); if (t) { p.title = t; saveProject(p); } return send(res, 200, { project: loadProject(b.id) }); }
    }
    const m = u.pathname.match(/^\/api\/job\/(\d+)$/);
    if (m) { const j = jobs.get(+m[1]); if (!j) return send(res, 404, { error: "gone" }); const from = +(u.searchParams.get("from") || 0); return send(res, 200, { status: j.status, step: j.step, lines: j.lines.slice(from), total: j.lines.length }); }
    send(res, 404, { error: "not found" });
  } catch (e) {
    send(res, 400, { error: e.message || String(e) });
  }
}

export function startServer({ port = 0, host = "127.0.0.1" } = {}) {
  return new Promise((resolve) => {
    const server = http.createServer(handle);
    server.listen(port, host, () => resolve({ server, port: server.address().port }));
  });
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  startServer({ port: +(process.env.PORT || 5174) }).then(({ port }) => console.log(`SNES Recomp Studio on http://127.0.0.1:${port}/`));
}
