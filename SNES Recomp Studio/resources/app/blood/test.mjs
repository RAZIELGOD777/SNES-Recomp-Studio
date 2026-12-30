import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
const html = readFileSync(new URL("../dist/index.html",import.meta.url),"utf8");
const encoded = html.match(/const encodedMenu = "([^"]+)"/)[1];
const api = new WebAssembly.Instance(new WebAssembly.Module(Buffer.from(encoded, "base64"))).exports;
for (let action=0; action<8; action++) {
  for (let flags=0; flags<8; flags++) {
    const busy = flags & 1, running = (flags>>1)&1, ghidra = flags>>2;
    const expected = busy || running ? action===7 : action!==7 && (action!==5 || !!ghidra);
    assert.equal(api.allowed(action,busy,running,ghidra), +expected);
  }
}
assert.equal(api.navigate(0,-1,3),2);
assert.equal(api.navigate(2,1,3),0);
assert.equal(api.navigate(0,1,0),-1);
assert.equal(api.phase(0,0,-1),3);
assert.equal(api.phase(1,1,1),1);
assert.equal(api.phase(0,1,0),2);
assert.equal(api.phase(0,0,0),0);
const colors = new Set();
for(let y=0; y<96; y++) for(let x=0; x<320; x++) colors.add(api.pixel(x,y));
assert.ok(colors.size >= 6 && Math.min(...colors) >= 0 && Math.max(...colors) < 8);
console.log("Blood action, navigation, status and landscape checks passed.");
