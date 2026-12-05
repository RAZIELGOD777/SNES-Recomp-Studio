// Recomp Studios: a Ghidra project for a game, with its memory map, entry points,
// hardware register names, auto-analysis and decompiled C.
// analyzeHeadless <dir> game -import <image> [-loader BinaryLoader] -processor <lang>
//   -noanalysis -scriptPath <this dir> -postScript StudioGhidra.java <in.json>
// in.json:
//  { "blocks":  [ { "name", "kind": "rom"|"ram"|"io", "offset", "addr", "size", "overlay": bool } ],
//                 (left out: keep the memory the loader made, e.g. an ELF's)
//    "entries": [ { "addr", "block"?, "name"? } ],
//    "labels":  [ { "addr", "name" } ],
//    "out": "<functions.json>", "decomp": "<dir for C files>" | null }
//@category RecompStudio

import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import com.google.gson.*;
import java.io.*;
import java.nio.file.*;
import java.util.*;

public class StudioGhidra extends GhidraScript {
    @Override
    public void run() throws Exception {
        JsonObject in = JsonParser.parseString(Files.readString(Path.of(getScriptArgs()[0]))).getAsJsonObject();
        Program p = currentProgram;
        Memory mem = p.getMemory();
        AddressSpace def = p.getAddressFactory().getDefaultAddressSpace();
        Map<String, AddressSpace> spaces = new HashMap<>();

        if (in.has("blocks") && in.getAsJsonArray("blocks").size() > 0) {
            byte[] image = Files.readAllBytes(Path.of(p.getExecutablePath()));
            for (MemoryBlock b : mem.getBlocks()) mem.removeBlock(b, monitor);
            for (JsonElement el : in.getAsJsonArray("blocks")) {
                JsonObject o = el.getAsJsonObject();
                String name = o.get("name").getAsString();
                String kind = o.has("kind") ? o.get("kind").getAsString() : "rom";
                long addr = o.get("addr").getAsLong(), size = o.get("size").getAsLong();
                boolean overlay = o.has("overlay") && o.get("overlay").getAsBoolean();
                Address a = def.getAddress(addr);
                MemoryBlock b;
                if (kind.equals("rom")) {
                    long off = o.get("offset").getAsLong();
                    if (off < 0 || off + size > image.length) { println("STUDIO: block " + name + " is past the end of the file, left out"); continue; }
                    b = mem.createInitializedBlock(name, a, new ByteArrayInputStream(image, (int) off, (int) size), size, monitor, overlay);
                    b.setExecute(true); b.setWrite(false);
                } else {
                    b = mem.createUninitializedBlock(name, a, size, overlay);
                    b.setWrite(true);
                    if (kind.equals("io")) b.setVolatile(true);
                }
                b.setRead(true);
                spaces.put(name, b.getStart().getAddressSpace());
            }
        }
        // Ghidra's guess that a function never returns clears real code after calls to it
        try { setAnalysisOption(p, "Non-Returning Functions - Discovered", "false"); } catch (Exception e) { }

        SymbolTable st = p.getSymbolTable();
        if (in.has("labels")) for (JsonElement el : in.getAsJsonArray("labels")) {
            JsonObject o = el.getAsJsonObject();
            Address a = def.getAddress(o.get("addr").getAsLong());
            if (mem.contains(a)) try { st.createLabel(a, o.get("name").getAsString(), SourceType.IMPORTED); } catch (Exception e) { }
        }
        int made = 0;
        if (in.has("entries")) for (JsonElement el : in.getAsJsonArray("entries")) {
            JsonObject o = el.getAsJsonObject();
            AddressSpace sp = o.has("block") && spaces.containsKey(o.get("block").getAsString()) ? spaces.get(o.get("block").getAsString()) : def;
            Address a = sp.getAddress(o.get("addr").getAsLong());
            if (!mem.contains(a)) continue;
            // processor state at the entry (the 65816's M/X/E flags decide how it decodes)
            if (o.has("context")) for (Map.Entry<String, JsonElement> c : o.getAsJsonObject("context").entrySet()) {
                ghidra.program.model.lang.Register r = p.getRegister(c.getKey());
                if (r != null) try { p.getProgramContext().setValue(r, a, a, java.math.BigInteger.valueOf(c.getValue().getAsLong())); } catch (Exception e) { }
            }
            new DisassembleCommand(a, null, true).applyTo(p, monitor);
            String nm = o.has("name") ? o.get("name").getAsString() : null;
            Function f = p.getFunctionManager().getFunctionAt(a);
            if (f == null && new CreateFunctionCmd(nm, a, null, nm == null ? SourceType.DEFAULT : SourceType.IMPORTED).applyTo(p, monitor)) made++;
            else if (f != null && nm != null) try { f.setName(nm, SourceType.IMPORTED); } catch (Exception e) { }
            if (o.has("name")) try { p.getSymbolTable().addExternalEntryPoint(a); } catch (Exception e) { }
        }
        println("STUDIO: " + made + " entry point(s) marked; running Ghidra's analysis...");
        analyzeAll(p);

        FunctionManager fm = p.getFunctionManager();
        JsonArray fns = new JsonArray();
        for (Function f : fm.getFunctions(true)) {
            JsonObject o = new JsonObject();
            o.addProperty("name", f.getName());
            o.addProperty("block", mem.getBlock(f.getEntryPoint()) != null ? mem.getBlock(f.getEntryPoint()).getName() : "");
            o.addProperty("entry", f.getEntryPoint().getOffset());
            o.addProperty("size", f.getBody().getNumAddresses());
            fns.add(o);
        }
        println("STUDIO: " + fns.size() + " functions found");
        if (in.has("out")) Files.writeString(Path.of(in.get("out").getAsString()), new GsonBuilder().create().toJson(fns));

        if (in.has("decomp") && !in.get("decomp").isJsonNull()) {
            Path dir = Path.of(in.get("decomp").getAsString());
            Files.createDirectories(dir);
            DecompInterface d = new DecompInterface();
            d.setOptions(new DecompileOptions());
            d.toggleCCode(true);
            d.openProgram(p);
            Map<String, StringBuilder> files = new TreeMap<>();
            int n = 0, ok = 0, total = fm.getFunctionCount();
            for (Function f : fm.getFunctions(true)) {
                if (monitor.isCancelled()) break;
                MemoryBlock b = mem.getBlock(f.getEntryPoint());
                String file = (b == null ? "other" : b.getName()).replaceAll("[^A-Za-z0-9_.-]", "_");
                StringBuilder sb = files.computeIfAbsent(file, k -> new StringBuilder("// " + k + ": decompiled by Ghidra for the Recomp Studio. A reading aid, not built.\n\n"));
                DecompileResults r = d.decompileFunction(f, 20, monitor);
                sb.append("// ").append(f.getName()).append(" @ ").append(f.getEntryPoint()).append("\n");
                if (r != null && r.decompileCompleted() && r.getDecompiledFunction() != null) { sb.append(r.getDecompiledFunction().getC()).append("\n"); ok++; }
                else sb.append("// (Ghidra could not decompile this one)\n\n");
                if (++n % 500 == 0) println("STUDIO: decompiled " + n + " / " + total);
            }
            d.dispose();
            StringBuilder all = new StringBuilder();
            for (Map.Entry<String, StringBuilder> e : files.entrySet()) {
                Files.writeString(dir.resolve(e.getKey() + ".c"), e.getValue().toString());
                all.append(e.getValue()).append("\n");
            }
            Files.writeString(dir.resolve("all.c"), all.toString());
            println("STUDIO: decompiled " + ok + " of " + n + " functions into " + dir);
        }
    }
}
