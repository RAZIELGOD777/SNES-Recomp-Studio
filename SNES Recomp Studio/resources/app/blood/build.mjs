import { execFileSync } from "node:child_process";
import { readFileSync, writeFileSync, rmSync } from "node:fs";
import { fileURLToPath } from "node:url";
process.chdir(fileURLToPath(new URL(".", import.meta.url)));
const file = "../dist/index.html";
const html = readFileSync(file, "utf8");
const slot = /const encodedMenu = "[A-Za-z0-9+/=]+";/;
if (!slot.test(html)) throw Error("Missing menu slot");
try {
  execFileSync("blood", ["build","--target","wasm32-unknown","--emit","cdylib","-o","menu.wasm"], {stdio:"inherit"});
  const wasm = readFileSync("menu.wasm");
  const api = new WebAssembly.Instance(new WebAssembly.Module(wasm)).exports;
  for (const k of ["pixel","navigate","allowed","phase"]) if (!api[k]) throw Error(k);
  writeFileSync(file, html.replace(slot, 'const encodedMenu = "' + wasm.toString("base64") + '";'));
} finally { rmSync("menu.wasm", {force:true}); }
