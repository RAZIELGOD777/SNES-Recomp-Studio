#!/usr/bin/env node
// SNES Recomp Studio: 65816 static recompiler.
//
//   node snesrecomp.mjs game.sfc outdir [--misses snesrs_misses.txt] [--title "Name"] [--report report.json]
//
// The 65816's instruction lengths depend on the M/X/E flags, so code is traced
// per (address, m, x, e) state, starting at the vectors and at every state the
// runtime's interpreter had to run while playing (snesrs_misses.txt). Each basic
// block becomes a C function; anything not found runs in the interpreter, which
// records it for the next recompile.
import fs from "node:fs";
import path from "node:path";

const argv = process.argv.slice(2);
const opt = (name) => { const i = argv.indexOf(name); return i >= 0 ? argv[i + 1] : null; };
const pos = argv.filter((a, i) => !a.startsWith("--") && !(i > 0 && argv[i - 1].startsWith("--")));
const [romPath, outDir] = pos;
if (!romPath || !outDir) { console.error("usage: snesrecomp.mjs game.sfc outdir [--misses file] [--title name] [--report file]"); process.exit(2); }

// ---------------------------------------------------------------- ROM --
let rom = fs.readFileSync(romPath);
if (rom.length % 1024 === 512) rom = rom.subarray(512);
const romSize = rom.length;
function headerScore(at, want) {
  if (at + 0x40 > romSize) return -100;
  const h = rom.subarray(at, at + 0x40);
  let score = 0;
  const reset = h[0x3c] | (h[0x3d] << 8);
  const chk = h[0x1e] | (h[0x1f] << 8), cmpl = h[0x1c] | (h[0x1d] << 8);
  if (((chk + cmpl) & 0xffff) === 0xffff) score += 4;
  if ((h[0x15] & ~0x10) === want) score += 3;
  if (reset < 0x8000) return -100;
  score += 1;
  const r = want === 0x20 ? ((at & ~0x7fff) | (reset & 0x7fff)) : ((at & ~0xffff) | reset);
  if (r < romSize) {
    const op = rom[r];
    if ([0x78, 0x18, 0x38, 0x9c, 0x4c, 0x5c, 0xc2, 0xe2, 0xa9, 0xa2].includes(op)) score += 3;
    if ([0x00, 0xff, 0xdb].includes(op)) score -= 4;
  }
  for (let i = 0; i < 21; i++) if (h[i] < 0x20 || h[i] > 0x7e) { score -= 1; break; }
  return score;
}
const lo = headerScore(0x7fc0, 0x20), hi = headerScore(0xffc0, 0x21), ex = headerScore(0x40ffc0, 0x25);
let hirom = false, exhirom = false, hdr = 0x7fc0;
if (ex > lo && ex > hi && ex >= 4) { exhirom = true; hirom = true; hdr = 0x40ffc0; }
else if (hi > lo) { hirom = true; hdr = 0xffc0; }
// Super FX boards: LoROM, plus the whole ROM in 64 KB banks at $40-$5F (Doom starts there)
const superfx = rom.length > 0x7fd6 && rom[0x7fd6] >= 0x13 && rom[0x7fd6] <= 0x1a && lo >= 0;
if (superfx) { hirom = false; exhirom = false; hdr = 0x7fc0; }
// SA-1 boards: the Super MMC's start-up layout (1 MB blocks 0-3 at $00/$20/$80/$A0, HiROM view at $C0-$FF)
const sa1 = rom.length > 0x7fd6 && (rom[0x7fd6] === 0x34 || rom[0x7fd6] === 0x35) && lo >= 0;
if (sa1) { hirom = false; exhirom = false; hdr = 0x7fc0; }
// S-DD1 boards: LoROM, banks C0-FF through its bank controller (start-up: linear 4 MB)
const sdd1 = rom.length > 0x7fd6 && (rom[0x7fd6] === 0x43 || rom[0x7fd6] === 0x45) && (rom[0x7fd5] & 0xef) === 0x22;
if (sdd1) { hirom = false; exhirom = false; hdr = 0x7fc0; }
const title = opt("--title") || rom.toString("latin1", hdr, hdr + 21).replace(/[^\x20-\x7e]/g, "").trim() || path.basename(romPath);

function mirror(addr, size) {
  let base = 0, mask = 1 << 24;
  while (addr >= size) {
    while (!(addr & mask)) mask >>>= 1;
    addr -= mask;
    if (size > mask) { size -= mask; base += mask; }
    mask >>>= 1;
  }
  return base + addr;
}
// ROM offset of a CPU address, or -1 (RAM, I/O, SRAM)
function romOff(a) {
  const bank = (a >>> 16) & 0xff, off = a & 0xffff;
  const sys = (bank & 0x40) === 0;
  if (bank === 0x7e || bank === 0x7f) return -1;
  if (sys && off < 0x6000) return -1;
  let o = -1;
  if (sdd1) {
    if (sys) o = off >= 0x8000 ? (bank & 0x3f) * 0x8000 + (off - 0x8000) : -1;
    else if (bank >= 0xc0) o = (bank & 0x3f) * 0x10000 + off;
    return o < 0 ? -1 : mirror(o, romSize);
  }
  if (sa1) {
    if (sys) o = off >= 0x8000 ? ((((bank & 0x80) >> 6) | ((bank >> 5) & 1)) << 20) + (bank & 0x1f) * 0x8000 + (off - 0x8000) : -1;
    else if (bank >= 0xc0) o = (bank & 0x3f) * 0x10000 + off;
    return o < 0 ? -1 : mirror(o, romSize);
  }
  if (superfx) {
    const b = bank & 0x7f;
    if (b < 0x40) o = off >= 0x8000 ? (b & 0x3f) * 0x8000 + (off - 0x8000) : -1;
    else if (b < 0x60) o = (b & 0x1f) * 0x10000 + off;
    return o < 0 ? -1 : mirror(o, romSize);
  }
  if (!hirom) {
    if (off >= 0x8000) o = (bank & 0x7f) * 0x8000 + (off - 0x8000);
    else if (!sys && (bank & 0x7f) < 0x70) o = (bank & 0x7f) * 0x8000 + off;
  } else {
    if (sys && off < 0x8000) return -1;
    o = (bank & 0x3f) * 0x10000 + off;
    if (exhirom && !(bank & 0x80)) o += 0x400000;
  }
  return o < 0 ? -1 : mirror(o, romSize);
}
const rd8 = (a) => { const o = romOff(a); return o < 0 ? null : rom[o]; };

// -------------------------------------------------------------- opcodes --
const D = new Array(256);
const put = (op, m, mode) => { D[op] = { m, mode }; };
const ALU = ["ORA", "AND", "EOR", "ADC", "STA", "LDA", "CMP", "SBC"];
for (let g = 0; g < 8; g++) {
  const b = g << 5;
  put(b + 0x01, ALU[g], "idpx"); put(b + 0x03, ALU[g], "sr"); put(b + 0x05, ALU[g], "dp"); put(b + 0x07, ALU[g], "idpl");
  put(b + 0x09, ALU[g], "immm"); put(b + 0x0d, ALU[g], "abs"); put(b + 0x0f, ALU[g], "long");
  put(b + 0x11, ALU[g], "idpy"); put(b + 0x12, ALU[g], "idp"); put(b + 0x13, ALU[g], "sry"); put(b + 0x15, ALU[g], "dpx");
  put(b + 0x17, ALU[g], "idply"); put(b + 0x19, ALU[g], "absy"); put(b + 0x1d, ALU[g], "absx"); put(b + 0x1f, ALU[g], "longx");
}
put(0x89, "BIT", "immm");
for (const [m, b] of [["ASL", 0x00], ["ROL", 0x20], ["LSR", 0x40], ["ROR", 0x60]]) {
  put(b + 0x06, m, "dp"); put(b + 0x0a, m, "acc"); put(b + 0x0e, m, "abs"); put(b + 0x16, m, "dpx"); put(b + 0x1e, m, "absx");
}
put(0xe6, "INC", "dp"); put(0xee, "INC", "abs"); put(0xf6, "INC", "dpx"); put(0xfe, "INC", "absx"); put(0x1a, "INC", "acc");
put(0xc6, "DEC", "dp"); put(0xce, "DEC", "abs"); put(0xd6, "DEC", "dpx"); put(0xde, "DEC", "absx"); put(0x3a, "DEC", "acc");
put(0x04, "TSB", "dp"); put(0x0c, "TSB", "abs"); put(0x14, "TRB", "dp"); put(0x1c, "TRB", "abs");
put(0x24, "BIT", "dp"); put(0x2c, "BIT", "abs"); put(0x34, "BIT", "dpx"); put(0x3c, "BIT", "absx");
put(0x64, "STZ", "dp"); put(0x74, "STZ", "dpx"); put(0x9c, "STZ", "abs"); put(0x9e, "STZ", "absx");
put(0xa0, "LDY", "immx"); put(0xa4, "LDY", "dp"); put(0xb4, "LDY", "dpx"); put(0xac, "LDY", "abs"); put(0xbc, "LDY", "absx");
put(0xa2, "LDX", "immx"); put(0xa6, "LDX", "dp"); put(0xb6, "LDX", "dpy"); put(0xae, "LDX", "abs"); put(0xbe, "LDX", "absy");
put(0x84, "STY", "dp"); put(0x94, "STY", "dpx"); put(0x8c, "STY", "abs");
put(0x86, "STX", "dp"); put(0x96, "STX", "dpy"); put(0x8e, "STX", "abs");
put(0xc0, "CPY", "immx"); put(0xc4, "CPY", "dp"); put(0xcc, "CPY", "abs");
put(0xe0, "CPX", "immx"); put(0xe4, "CPX", "dp"); put(0xec, "CPX", "abs");
const IMP = { 0xaa: "TAX", 0xa8: "TAY", 0x8a: "TXA", 0x98: "TYA", 0x9b: "TXY", 0xbb: "TYX", 0xba: "TSX", 0x9a: "TXS", 0x5b: "TCD", 0x7b: "TDC",
  0x1b: "TCS", 0x3b: "TSC", 0xeb: "XBA", 0xe8: "INX", 0xc8: "INY", 0xca: "DEX", 0x88: "DEY", 0x18: "CLC", 0x38: "SEC", 0x58: "CLI", 0x78: "SEI",
  0xb8: "CLV", 0xd8: "CLD", 0xf8: "SED", 0xfb: "XCE", 0x48: "PHA", 0xda: "PHX", 0x5a: "PHY", 0x08: "PHP", 0x8b: "PHB", 0x4b: "PHK", 0x0b: "PHD",
  0x68: "PLA", 0xfa: "PLX", 0x7a: "PLY", 0x28: "PLP", 0xab: "PLB", 0x2b: "PLD", 0x60: "RTS", 0x6b: "RTL", 0x40: "RTI", 0xea: "NOP", 0xcb: "WAI", 0xdb: "STP" };
for (const [op, m] of Object.entries(IMP)) put(Number(op), m, "imp");
put(0xc2, "REP", "imm8"); put(0xe2, "SEP", "imm8");
for (const [op, m] of [[0x10, "BPL"], [0x30, "BMI"], [0x50, "BVC"], [0x70, "BVS"], [0x90, "BCC"], [0xb0, "BCS"], [0xd0, "BNE"], [0xf0, "BEQ"], [0x80, "BRA"]]) put(op, m, "rel");
put(0x82, "BRL", "rel16");
put(0x4c, "JMP", "abs"); put(0x5c, "JML", "long"); put(0x6c, "JMP", "ind"); put(0x7c, "JMP", "indx"); put(0xdc, "JML", "indl");
put(0x20, "JSR", "abs"); put(0xfc, "JSR", "indx"); put(0x22, "JSL", "long");
put(0x00, "BRK", "sig"); put(0x02, "COP", "sig"); put(0x42, "WDM", "sig");
put(0xf4, "PEA", "pea"); put(0xd4, "PEI", "pei"); put(0x62, "PER", "per");
put(0x54, "MVN", "mv"); put(0x44, "MVP", "mv");

function opLen(mode, st) {
  switch (mode) {
    case "imp": case "acc": return 1;
    case "immm": return st.m ? 2 : 3;
    case "immx": return st.x ? 2 : 3;
    case "imm8": case "dp": case "dpx": case "dpy": case "idp": case "idpl": case "idpx": case "idpy": case "idply": case "sr": case "sry": case "rel": case "sig": case "pei": return 2;
    case "abs": case "absx": case "absy": case "rel16": case "mv": case "ind": case "indx": case "indl": case "pea": case "per": return 3;
    case "long": case "longx": return 4;
  }
  return 1;
}

// ---------------------------------------------------------------- trace --
const keyOf = (a, st) => ((a & 0xffffff) | (st.m << 24) | (st.x << 25) | (st.e << 26)) >>> 0;
const roots = new Map();
const work = [];
function addRoot(a, st) {
  a &= 0xffffff;
  if (romOff(a) < 0) return;
  if (st.e) st = { m: 1, x: 1, e: 1 };
  const k = keyOf(a, st);
  if (roots.has(k)) return;
  roots.set(k, true);
  work.push({ a, st: { ...st } });
}
const vec = (o) => rd8(o) | (rd8(o + 1) << 8);
addRoot(vec(0xfffc), { m: 1, x: 1, e: 1 });
for (const v of [0xfffa, 0xfffe, 0xfff4]) { const t = vec(v); if (t >= 0x8000) addRoot(t, { m: 1, x: 1, e: 1 }); }
for (const v of [0xffea, 0xffee, 0xffe4, 0xffe6]) {
  const t = vec(v);
  if (t < 0x8000) continue;
  for (const m of [0, 1]) for (const x of [0, 1]) addRoot(t, { m, x, e: 0 });
}
let learned = 0;
const missFile = opt("--misses");
if (missFile && fs.existsSync(missFile)) {
  for (const line of fs.readFileSync(missFile, "utf8").split(/\r?\n/)) {
    const mm = line.match(/^0x([0-9A-Fa-f]+)/);
    if (!mm) continue;
    const k = parseInt(mm[1], 16) >>> 0;
    const st = { m: (k >>> 24) & 1, x: (k >>> 25) & 1, e: (k >>> 26) & 1 };
    if (!roots.has(k)) learned++;
    addRoot(k & 0xffffff, st);
  }
}

let blocks = new Map();
// pass 1 finds every start; pass 2 cuts blocks where another block starts, so no code is generated twice
function traceAll(stopAtRoots) {
const out = new Map();
const queue = stopAtRoots ? [...roots.keys()].map((k) => ({ a: k & 0xffffff, st: { m: (k >>> 24) & 1, x: (k >>> 25) & 1, e: (k >>> 26) & 1 } })) : work;
while (queue.length) {
  const r = queue.pop();
  const key = keyOf(r.a, r.st);
  if (out.has(key)) continue;
  const insns = [];
  let a = r.a;
  let st = { ...r.st };
  let carry = null; // known carry (for XCE)
  let phpState = null; // state saved by the last PHP in this block (PLP usually restores it)
  let n = 0;
  for (; n < 96; n++) {
    if (stopAtRoots && n > 0 && roots.has(keyOf(a, st))) break;
    const op = rd8(a);
    if (op === null) break;
    const d = D[op];
    const len = opLen(d.mode, st);
    let ok = true;
    const bytes = [op];
    for (let i = 1; i < len; i++) {
      const b = rd8((a & 0xff0000) | ((a + i) & 0xffff));
      if (b === null) { ok = false; break; }
      bytes.push(b);
    }
    if (!ok) break;
    const ins = { a, op, d, len, bytes, st: { ...st } };
    insns.push(ins);
    const next = (a & 0xff0000) | ((a + len) & 0xffff);
    const w = bytes[1] | (bytes[2] << 8);
    let end = false;
    switch (d.m) {
      case "REP": case "SEP": {
        const bits = bytes[1];
        if (!st.e) {
          if (bits & 0x20) st.m = d.m === "SEP" ? 1 : 0;
          if (bits & 0x10) st.x = d.m === "SEP" ? 1 : 0;
        }
        if (bits & 1) carry = d.m === "SEP" ? 1 : 0;
        break;
      }
      case "CLC": carry = 0; break;
      case "SEC": carry = 1; break;
      case "XCE":
        if (carry !== null) {
          const ns = carry ? { m: 1, x: 1, e: 1 } : { m: st.m, x: st.x, e: 0 };
          if (st.e) { ns.m = 1; ns.x = 1; }
          ins.after = ns;
          addRoot(next, ns);
        }
        end = true;
        break;
      case "PHP": phpState = { ...st }; break;
      case "PLP": addRoot(next, phpState || st); end = true; break;
      case "RTI": case "RTS": case "RTL": case "STP": case "WAI": case "BRK": case "COP": end = true; break;
      case "BPL": case "BMI": case "BVC": case "BVS": case "BCC": case "BCS": case "BNE": case "BEQ": case "BRA": {
        const t = (a & 0xff0000) | ((next + ((bytes[1] << 24) >> 24)) & 0xffff);
        addRoot(t, st);
        if (d.m === "BRA") end = true;
        break;
      }
      case "BRL": addRoot((a & 0xff0000) | ((next + ((w << 16) >> 16)) & 0xffff), st); end = true; break;
      case "JMP":
        if (d.mode === "abs") addRoot((a & 0xff0000) | w, st);
        end = true;
        break;
      case "JML": if (d.mode === "long") addRoot(w | (bytes[3] << 16), st); end = true; break;
      case "JSR":
        if (d.mode === "abs") addRoot((a & 0xff0000) | w, st);
        addRoot(next, st);
        end = true;
        break;
      case "JSL": addRoot(w | (bytes[3] << 16), st); addRoot(next, st); end = true; break;
      default: break;
    }
    if (d.m !== "CLC" && d.m !== "SEC" && d.m !== "REP" && d.m !== "SEP") carry = d.m === "XCE" ? null : (["ADC", "SBC", "CMP", "CPX", "CPY", "ASL", "LSR", "ROL", "ROR", "PLP", "RTI"].includes(d.m) ? null : carry);
    if (end) break;
    if (((a + len) & 0xffff) < (a & 0xffff)) break; // wrapped around the bank
    a = next;
  }
  if (n === 96) addRoot(a, st); // too long for one block: carry on in the next
  out.set(key, { key, a: r.a, insns });
}
return out;
}
traceAll(false);
blocks = traceAll(true);

// -------------------------------------------------------------- codegen --
const hx = (v, n = 4) => "0x" + (v >>> 0).toString(16).toUpperCase().padStart(n, "0");
function eaCode(mode, b) {
  const n8 = hx(b[1], 2), n16 = hx(b[1] | (b[2] << 8)), n24 = hx(b[1] | (b[2] << 8) | (b[3] << 16), 6);
  switch (mode) {
    case "dp": return { ea: `ea_dp(${n8})`, w16: 1 };
    case "dpx": return { ea: `ea_dpi(${n8}, cpu.x)`, w16: 1 };
    case "dpy": return { ea: `ea_dpi(${n8}, cpu.y)`, w16: 1 };
    case "idp": return { ea: `ea_idp(${n8})`, w16: 0 };
    case "idpl": return { ea: `ea_idpl(${n8})`, w16: 0 };
    case "idpx": return { ea: `ea_idpx(${n8})`, w16: 0 };
    case "idpy": return { ea: `ea_idpy(${n8})`, w16: 0 };
    case "idply": return { ea: `ea_idply(${n8})`, w16: 0 };
    case "abs": return { ea: `ea_abs(${n16})`, w16: 0 };
    case "absx": return { ea: `ea_absi(${n16}, cpu.x)`, w16: 0 };
    case "absy": return { ea: `ea_absi(${n16}, cpu.y)`, w16: 0 };
    case "long": return { ea: `${n24}u`, w16: 0 };
    case "longx": return { ea: `ea_longx(${n24}u)`, w16: 0 };
    case "sr": return { ea: `ea_sr(${n8})`, w16: 1 };
    case "sry": return { ea: `ea_sry(${n8})`, w16: 0 };
  }
  return null;
}

// emits one instruction; returns true when the block ends there
function emit(ins, L) {
  const { a, d, bytes, len, st } = ins;
  const wm = !st.m, wx = !st.x;
  const pb = (a >>> 16) & 0xff;
  const next = ((a & 0xff0000) | ((a + len) & 0xffff)) >>> 0;
  const nextpc = hx(next & 0xffff);
  const page = hx((a >>> 12) & 0xfff, 3);
  const fetch = `cpu.cyc += snes_speed[${page}] * ${len};`;
  const w = bytes[1] | (bytes[2] << 8);
  const imm = hx(d.mode === "immm" ? (wm ? w : bytes[1]) : d.mode === "immx" ? (wx ? w : bytes[1]) : bytes[1], d.mode === "immm" && wm || d.mode === "immx" && wx ? 4 : 2);
  const E = eaCode(d.mode, bytes);
  const ret = (pcExpr) => `cpu.pc = ${pcExpr}; return 0;`;
  let body = "";
  // absolute / long operands: the operand's top byte is the last one on the bus (open bus for unmapped reads)
  const ob = d.mode === "abs" || d.mode === "absx" || d.mode === "absy" ? hx(bytes[2], 2) : d.mode === "long" || d.mode === "longx" ? hx(bytes[3], 2) : null;
  const rd = (wide) => (ob ? (wide ? `rdwo(ea, ${ob})` : `snes_rd8o(ea, ${ob})`) : wide ? `rdw(ea, ${E.w16})` : `RD8(ea)`);
  const wr = (wide, v) => (wide ? `wrw(ea, ${E.w16}, ${v});` : `WR8(ea, (uint8_t)(${v}));`);
  const val = (wide) => (d.mode === "immm" || d.mode === "immx" ? imm : rd(wide));
  const pre = E ? `uint32_t ea = ${E.ea}; ` : "";
  const rmw = (f8, f16) => {
    if (d.mode === "acc") return `IO(1); ${wm ? f16("cpu.a", "cpu.a") : `SET_A8(${f8("A8")}); SETNZ8(A8);`}`;
    return `${pre}uint16_t v = ${rd(wm)}; IO(1); ${wm ? f16("v", "v") : `v = ${f8("(uint8_t)v")}; SETNZ8(v);`} ${wr(wm, "v")}`;
  };
  switch (d.m) {
    case "ORA": body = wm ? `${pre}cpu.a |= ${val(1)}; SETNZ16(cpu.a);` : `${pre}SET_A8(A8 | ${val(0)}); SETNZ8(A8);`; break;
    case "AND": body = wm ? `${pre}cpu.a &= ${val(1)}; SETNZ16(cpu.a);` : `${pre}SET_A8(A8 & ${val(0)}); SETNZ8(A8);`; break;
    case "EOR": body = wm ? `${pre}cpu.a ^= ${val(1)}; SETNZ16(cpu.a);` : `${pre}SET_A8(A8 ^ ${val(0)}); SETNZ8(A8);`; break;
    case "ADC": body = wm ? `${pre}cpu.a = adc16(cpu.a, ${val(1)});` : `${pre}SET_A8(adc8(A8, (uint8_t)${val(0)}));`; break;
    case "SBC": body = wm ? `${pre}cpu.a = sbc16(cpu.a, ${val(1)});` : `${pre}SET_A8(sbc8(A8, (uint8_t)${val(0)}));`; break;
    case "CMP": body = wm ? `${pre}cmp16(cpu.a, ${val(1)});` : `${pre}cmp8(A8, (uint8_t)${val(0)});`; break;
    case "LDA": body = wm ? `${pre}cpu.a = ${val(1)}; SETNZ16(cpu.a);` : `${pre}{ uint8_t v = (uint8_t)${val(0)}; SET_A8(v); SETNZ8(v); }`; break;
    case "STA": body = `${pre}${wr(wm, "cpu.a")}`; break;
    case "STZ": body = `${pre}${wr(wm, "0")}`; break;
    case "BIT":
      if (d.mode === "immm") body = `cpu.z = ((${wm ? "cpu.a" : "A8"}) & ${imm}) == 0;`;
      else body = `${pre}uint16_t v = ${rd(wm)}; ` + (wm ? "cpu.z = (cpu.a & v) == 0; cpu.n = v & 0x8000; cpu.v = (v >> 14) & 1;" : "cpu.z = (A8 & v) == 0; cpu.n = v & 0x80; cpu.v = (v >> 6) & 1;");
      break;
    case "ASL": body = rmw((x) => `(cpu.c = (${x} >> 7) & 1, (uint8_t)(${x} << 1))`, (x) => `cpu.c = ${x} >> 15; ${x} = (uint16_t)(${x} << 1); SETNZ16(${x});`); break;
    case "LSR": body = rmw((x) => `(cpu.c = ${x} & 1, (uint8_t)(${x} >> 1))`, (x) => `cpu.c = ${x} & 1; ${x} >>= 1; SETNZ16(${x});`); break;
    case "ROL": body = rmw((x) => `rol8(${x})`, (x) => `${x} = rol16(${x});`); break;
    case "ROR": body = rmw((x) => `ror8(${x})`, (x) => `${x} = ror16(${x});`); break;
    case "INC": body = rmw((x) => `(uint8_t)(${x} + 1)`, (x) => `${x}++; SETNZ16(${x});`); break;
    case "DEC": body = rmw((x) => `(uint8_t)(${x} - 1)`, (x) => `${x}--; SETNZ16(${x});`); break;
    case "TSB": body = `${pre}uint16_t v = ${rd(wm)}; IO(1); cpu.z = ((${wm ? "cpu.a" : "A8"}) & v) == 0; v |= ${wm ? "cpu.a" : "A8"}; ${wr(wm, "v")}`; break;
    case "TRB": body = `${pre}uint16_t v = ${rd(wm)}; IO(1); cpu.z = ((${wm ? "cpu.a" : "A8"}) & v) == 0; v &= (uint16_t)~(${wm ? "cpu.a" : "A8"}); ${wr(wm, "v")}`; break;
    case "LDX": body = `${pre}cpu.x = ${val(wx)}; ${wx ? "SETNZ16(cpu.x);" : "SETNZ8(cpu.x);"}`; break;
    case "LDY": body = `${pre}cpu.y = ${val(wx)}; ${wx ? "SETNZ16(cpu.y);" : "SETNZ8(cpu.y);"}`; break;
    case "STX": body = `${pre}${wr(wx, "cpu.x")}`; break;
    case "STY": body = `${pre}${wr(wx, "cpu.y")}`; break;
    case "CPX": body = wx ? `${pre}cmp16(cpu.x, ${val(1)});` : `${pre}cmp8((uint8_t)cpu.x, (uint8_t)${val(0)});`; break;
    case "CPY": body = wx ? `${pre}cmp16(cpu.y, ${val(1)});` : `${pre}cmp8((uint8_t)cpu.y, (uint8_t)${val(0)});`; break;
    case "TAX": body = wx ? "IO(1); cpu.x = cpu.a; SETNZ16(cpu.x);" : "IO(1); cpu.x = A8; SETNZ8(cpu.x);"; break;
    case "TAY": body = wx ? "IO(1); cpu.y = cpu.a; SETNZ16(cpu.y);" : "IO(1); cpu.y = A8; SETNZ8(cpu.y);"; break;
    case "TXA": body = wm ? "IO(1); cpu.a = cpu.x; SETNZ16(cpu.a);" : "IO(1); SET_A8(cpu.x); SETNZ8(cpu.x);"; break;
    case "TYA": body = wm ? "IO(1); cpu.a = cpu.y; SETNZ16(cpu.a);" : "IO(1); SET_A8(cpu.y); SETNZ8(cpu.y);"; break;
    case "TXY": body = `IO(1); cpu.y = cpu.x; ${wx ? "SETNZ16(cpu.y);" : "SETNZ8(cpu.y);"}`; break;
    case "TYX": body = `IO(1); cpu.x = cpu.y; ${wx ? "SETNZ16(cpu.x);" : "SETNZ8(cpu.x);"}`; break;
    case "TSX": body = wx ? "IO(1); cpu.x = cpu.s; SETNZ16(cpu.x);" : "IO(1); cpu.x = cpu.s & 0xff; SETNZ8(cpu.x);"; break;
    case "TXS": body = st.e ? "IO(1); cpu.s = (uint16_t)(0x100 | (cpu.x & 0xff));" : "IO(1); cpu.s = cpu.x;"; break;
    case "TCD": body = "IO(1); cpu.d = cpu.a; SETNZ16(cpu.d);"; break;
    case "TDC": body = "IO(1); cpu.a = cpu.d; SETNZ16(cpu.a);"; break;
    case "TCS": body = st.e ? "IO(1); cpu.s = (uint16_t)(0x100 | (cpu.a & 0xff));" : "IO(1); cpu.s = cpu.a;"; break;
    case "TSC": body = "IO(1); cpu.a = cpu.s; SETNZ16(cpu.a);"; break;
    case "XBA": body = "IO(2); cpu.a = (uint16_t)((cpu.a >> 8) | (cpu.a << 8)); SETNZ8(cpu.a);"; break;
    case "INX": body = wx ? "IO(1); cpu.x++; SETNZ16(cpu.x);" : "IO(1); cpu.x = (cpu.x + 1) & 0xff; SETNZ8(cpu.x);"; break;
    case "INY": body = wx ? "IO(1); cpu.y++; SETNZ16(cpu.y);" : "IO(1); cpu.y = (cpu.y + 1) & 0xff; SETNZ8(cpu.y);"; break;
    case "DEX": body = wx ? "IO(1); cpu.x--; SETNZ16(cpu.x);" : "IO(1); cpu.x = (cpu.x - 1) & 0xff; SETNZ8(cpu.x);"; break;
    case "DEY": body = wx ? "IO(1); cpu.y--; SETNZ16(cpu.y);" : "IO(1); cpu.y = (cpu.y - 1) & 0xff; SETNZ8(cpu.y);"; break;
    case "CLC": body = "IO(1); cpu.c = 0;"; break;
    case "SEC": body = "IO(1); cpu.c = 1;"; break;
    case "CLI": L.push(`    ${fetch} IO(1); cpu.i = 0; ${ret(nextpc)}`); return true; /* an IRQ may be waiting */
    case "SEI": body = "IO(1); cpu.i = 1;"; break;
    case "CLV": body = "IO(1); cpu.v = 0;"; break;
    case "CLD": body = "IO(1); cpu.dec = 0;"; break;
    case "SED": body = "IO(1); cpu.dec = 1;"; break;
    case "REP": body = `IO(1); P_SET((uint8_t)(P_GET() & ~${hx(bytes[1], 2)}));`; break;
    case "SEP": body = `IO(1); P_SET((uint8_t)(P_GET() | ${hx(bytes[1], 2)}));`; break;
    case "XCE":
      L.push(`    ${fetch} { IO(1); const uint8_t c = cpu.c; cpu.c = cpu.e; cpu.e = c; if (cpu.e) { cpu.mf = 1; cpu.xf = 1; cpu.s = (uint16_t)(0x100 | (cpu.s & 0xff)); snes_index_width(); } } ${ret(nextpc)}`);
      return true;
    case "PHA": body = wm ? "IO(1); PUSH16(cpu.a);" : "IO(1); PUSH8(A8);"; break;
    case "PHX": body = wx ? "IO(1); PUSH16(cpu.x);" : "IO(1); PUSH8((uint8_t)cpu.x);"; break;
    case "PHY": body = wx ? "IO(1); PUSH16(cpu.y);" : "IO(1); PUSH8((uint8_t)cpu.y);"; break;
    case "PHP": body = "IO(1); PUSH8(P_GET());"; break;
    case "PHB": body = "IO(1); PUSH8(cpu.db);"; break;
    case "PHK": body = "IO(1); PUSH8(cpu.pb);"; break;
    case "PHD": body = "IO(1); PUSH16(cpu.d);"; break;
    case "PLA": body = wm ? "IO(2); cpu.a = PULL16(); SETNZ16(cpu.a);" : "IO(2); SET_A8(PULL8()); SETNZ8(A8);"; break;
    case "PLX": body = wx ? "IO(2); cpu.x = PULL16(); SETNZ16(cpu.x);" : "IO(2); cpu.x = PULL8(); SETNZ8(cpu.x);"; break;
    case "PLY": body = wx ? "IO(2); cpu.y = PULL16(); SETNZ16(cpu.y);" : "IO(2); cpu.y = PULL8(); SETNZ8(cpu.y);"; break;
    case "PLB": body = "IO(2); cpu.db = PULL8(); SETNZ8(cpu.db);"; break;
    case "PLD": body = "IO(2); cpu.d = PULL16(); SETNZ16(cpu.d);"; break;
    case "PLP": L.push(`    ${fetch} IO(2); P_SET(PULL8()); ${ret(nextpc)}`); return true;
    case "PEA": body = `PUSH16(${hx(w)});`; break;
    case "PEI": body = `{ const uint16_t pa = ea_dp(${hx(bytes[1], 2)}); PUSH16(rd16_bank0(pa)); }`; break;
    case "PER": body = `IO(1); PUSH16((uint16_t)(${nextpc} + ${hx(w)}));`; break;
    case "NOP": body = "IO(1);"; break;
    case "WDM": body = ""; break;
    case "BPL": case "BMI": case "BVC": case "BVS": case "BCC": case "BCS": case "BNE": case "BEQ": case "BRA": {
      const cond = { BPL: "!cpu.n", BMI: "cpu.n", BVC: "!cpu.v", BVS: "cpu.v", BCC: "!cpu.c", BCS: "cpu.c", BNE: "!cpu.z", BEQ: "cpu.z", BRA: "1" }[d.m];
      const t = (next + ((bytes[1] << 24) >> 24)) & 0xffff;
      const cross = st.e && ((t ^ next) & 0xff00) ? " IO(1);" : "";
      L.push(`    ${fetch} if (${cond}) { IO(1);${cross} ${ret(hx(t))} }`);
      if (d.m === "BRA") return true;
      return false;
    }
    case "BRL": L.push(`    ${fetch} IO(1); ${ret(hx((next + ((w << 16) >> 16)) & 0xffff))}`); return true;
    case "JMP":
      if (d.mode === "abs") { L.push(`    ${fetch} ${ret(hx(w))}`); return true; }
      if (d.mode === "ind") { L.push(`    ${fetch} ${ret(`rd16_bank0(${hx(w)})`)}`); return true; }
      L.push(`    ${fetch} IO(1); ${ret(`RD16B(((uint32_t)${hx(pb, 2)} << 16) | (uint16_t)(${hx(w)} + cpu.x))`)}`);
      return true;
    case "JML":
      if (d.mode === "long") { L.push(`    ${fetch} cpu.pb = ${hx(bytes[3], 2)}; ${ret(hx(w))}`); return true; }
      L.push(`    ${fetch} { const uint32_t t = rd24_bank0(${hx(w)}); cpu.pb = (uint8_t)(t >> 16); ${ret("(uint16_t)t")} }`);
      return true;
    case "JSR":
      if (d.mode === "abs") { L.push(`    ${fetch} IO(1); PUSH16(${hx((next - 1) & 0xffff)}); ${ret(hx(w))}`); return true; }
      L.push(`    ${fetch} PUSH16(${hx((next - 1) & 0xffff)}); IO(1); ${ret(`RD16B(((uint32_t)${hx(pb, 2)} << 16) | (uint16_t)(${hx(w)} + cpu.x))`)}`);
      return true;
    case "JSL": L.push(`    ${fetch} PUSH8(${hx(pb, 2)}); IO(1); PUSH16(${hx((next - 1) & 0xffff)}); cpu.pb = ${hx(bytes[3], 2)}; ${ret(hx(w))}`); return true;
    case "RTS": L.push(`    ${fetch} IO(3); ${ret("(uint16_t)(PULL16() + 1)")}`); return true;
    case "RTL": L.push(`    ${fetch} IO(2); { const uint16_t r = (uint16_t)(PULL16() + 1); cpu.pb = PULL8(); ${ret("r")} }`); return true;
    case "RTI": L.push(`    ${fetch} IO(2); P_SET(PULL8()); { const uint16_t r = PULL16(); ${st.e ? "" : "cpu.pb = PULL8(); "}${ret("r")} }`); return true;
    case "BRK": L.push(`    ${fetch} cpu.pc = ${nextpc}; snes_brk(); return 0;`); return true;
    case "COP": L.push(`    ${fetch} cpu.pc = ${nextpc}; snes_cop(); return 0;`); return true;
    case "WAI": L.push(`    ${fetch} IO(2); cpu.waiting = 1; ${ret(nextpc)}`); return true;
    case "STP": L.push(`    ${fetch} IO(2); cpu.stopped = 1; ${ret(nextpc)}`); return true;
    case "MVN": case "MVP": {
      const dst = hx(bytes[1], 2), src = hx(bytes[2], 2), step = d.m === "MVN" ? "++" : "--";
      L.push(`    ${fetch} for (;;) { cpu.db = ${dst}; WR8(((uint32_t)${dst} << 16) | cpu.y, RD8(((uint32_t)${src} << 16) | cpu.x)); IO(2); cpu.x${step}; cpu.y${step}; snes_index_width();` +
        ` if (cpu.a-- == 0) break; if (cpu.cyc >= snes_deadline) CUT(${hx(a & 0xffff)}); cpu.cyc += snes_speed[${page}] * 3; }`);
      return false;
    }
    default:
      L.push(`    ${fetch} cpu.pc = ${hx(a & 0xffff)}; return 0; /* unknown */`);
      return true;
  }
  L.push(`    ${fetch} { ${body} }`);
  return false;
}

fs.mkdirSync(outDir, { recursive: true });
for (const f of fs.readdirSync(outDir)) if (/^blocks_\d+\.c$/.test(f) || f === "blocks_index.c") fs.rmSync(path.join(outDir, f));
const sorted = [...blocks.values()].sort((x, y) => x.key - y.key);
const PER_FILE = 1200;
const names = [];
let fileNo = 0;
const HEAD = ["/* Generated by SNES Recomp Studio (snesrecomp.mjs). Do not edit. */", "#define SNESRS_GEN 1", '#include "snesops.h"', ""];
for (let i = 0; i < sorted.length; i += PER_FILE) {
  const out = [...HEAD];
  for (const b of sorted.slice(i, i + PER_FILE)) {
    const name = `b_${hx(b.key, 8).slice(2)}`;
    names.push({ key: b.key, name });
    const L = [];
    let ended = false;
    for (let k = 0; k < b.insns.length; k++) {
      const ins = b.insns[k];
      if (emit(ins, L)) { ended = true; break; }
      const nxt = ((ins.a & 0xff0000) | ((ins.a + ins.len) & 0xffff)) >>> 0;
      if (k + 1 < b.insns.length) L.push(`    if (cpu.cyc >= snes_deadline) CUT(${hx(nxt & 0xffff)});`);
    }
    if (!ended) {
      const last = b.insns[b.insns.length - 1];
      const nxt = last ? ((last.a + last.len) & 0xffff) : (b.a & 0xffff);
      L.push(`    cpu.pc = ${hx(nxt)}; return 0;`);
    }
    out.push(`uint32_t ${name}(void) {`, ...L, "}", "");
  }
  fs.writeFileSync(path.join(outDir, `blocks_${fileNo}.c`), out.join("\n"));
  fileNo++;
}
const idx = ["/* Generated by SNES Recomp Studio (snesrecomp.mjs). Do not edit. */", '#include "snes.h"', ""];
for (const n of names) idx.push(`uint32_t ${n.name}(void);`);
idx.push("", "const SBlockEntry snesrs_blocks[] = {");
for (const n of names) idx.push(`    { ${hx(n.key, 8)}u, ${n.name} },`);
idx.push("    { 0, 0 }", "};", `const size_t snesrs_block_count = ${names.length};`, `const char snesrs_title[] = ${JSON.stringify(title)};`, "");
fs.writeFileSync(path.join(outDir, "blocks_index.c"), idx.join("\n"));
const report = { title, mapping: exhirom ? "ExHiROM" : hirom ? "HiROM" : "LoROM", romKB: romSize / 1024, blocks: names.length, files: fileNo, learned, instructions: sorted.reduce((s, b) => s + b.insns.length, 0) };
const rp = opt("--report");
if (rp) fs.writeFileSync(rp, JSON.stringify(report, null, 2));
console.log(`Recompiled ${report.instructions} instructions into ${report.blocks} blocks (${report.files} C files), ${report.mapping} ${report.romKB} KB${learned ? `; ${learned} new start(s) learned from play` : ""}.`);
