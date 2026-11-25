// Before analysis: RAM-resident copies (scatter table, docs/emu-plan.md), names from symbols.txt,
// function seeds at every ARM `push {..,lr}` / `str lr,[sp,#-4]!` prologue. Safe to re-run.
//@category KP
import java.io.ByteArrayInputStream;
import java.math.BigInteger;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;

import ghidra.app.script.GhidraScript;
import ghidra.app.util.NamespaceUtils;
import ghidra.program.model.address.Address;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.Namespace;
import ghidra.program.model.symbol.SourceType;

public class KpSetup extends GhidraScript {
	static final long BASE = 0x40000000L, CODE_END = 0x41000000L;
	// {src, dst, size}; the destinations are zero in the file
	static final long[][] COPIES = { { 0x41012ab0L, 0x41200000L, 0x7a838 }, { 0x4108d2e8L, 0x4127a838L, 0x1880 } };

	@Override
	public void run() throws Exception {
		Memory mem = currentProgram.getMemory();
		if (mem.getBlock("vectors") == null) {
			for (long[] c : COPIES) {
				byte[] b = new byte[(int) c[2]];
				mem.getBytes(toAddr(c[0]), b);
				mem.setBytes(toAddr(c[1]), b);
			}
			byte[] vec = new byte[0x5a4];
			mem.getBytes(toAddr(0x4108eb80L), vec);
			MemoryBlock blk = mem.createInitializedBlock("vectors", toAddr(0x01004000L),
				new ByteArrayInputStream(vec), vec.length, monitor, false);
			blk.setPermissions(true, true, true);
		}

		int named = 0, failed = 0;
		for (String line : Files.readAllLines(Path.of(getScriptArgs()[0]))) {
			int comma = line.lastIndexOf(',');
			if (comma < 0)
				continue;
			String name = line.substring(0, comma).strip();
			long a = Long.decode(line.substring(comma + 1).strip());
			try {
				named(func(a & ~1L, (a & 1) != 0), name);
				named++;
			}
			catch (Exception e) {
				printerr("symbol " + name + " @" + Long.toHexString(a) + ": " + e.getMessage());
				failed++;
			}
		}

		byte[] code = new byte[(int) (CODE_END - BASE)];
		mem.getBytes(toAddr(BASE), code);
		ByteBuffer bb = ByteBuffer.wrap(code).order(ByteOrder.LITTLE_ENDIAN);
		int seeds = 0;
		for (int o = 0; o < code.length; o += 4) {
			int w = bb.getInt(o);
			if ((w & 0xffff4000) == 0xe92d4000 || w == 0xe52de004) {
				if (getFunctionAt(toAddr(BASE + o)) == null && func(BASE + o, false) != null)
					seeds++;
			}
		}
		println("KpSetup: named " + named + ", failed " + failed + ", prologue seeds " + seeds);
	}

	Function func(long a, boolean thumb) throws Exception {
		Address addr = toAddr(a);
		Function f = getFunctionAt(addr);
		if (f != null)
			return f;
		if (thumb) { // drop ARM code that flow from earlier seeds put here
			clearListing(addr, addr.add(3));
			Register tmode = currentProgram.getRegister("TMode");
			currentProgram.getProgramContext().setValue(tmode, addr, addr, BigInteger.ONE);
		}
		disassemble(addr);
		return createFunction(addr, null);
	}

	void named(Function f, String full) throws Exception {
		if (f == null)
			throw new IllegalStateException("no function");
		int sep = full.lastIndexOf("::");
		Namespace ns = sep < 0 ? currentProgram.getGlobalNamespace()
				: NamespaceUtils.createNamespaceHierarchy(full.substring(0, sep), null, currentProgram, SourceType.IMPORTED);
		f.getSymbol().setNameAndNamespace(full.substring(sep < 0 ? 0 : sep + 2), ns, SourceType.IMPORTED);
	}
}
