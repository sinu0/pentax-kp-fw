// Before analysis of unpacked/subcpu.bin (RX113, loaded at 0xfffe0000): RAM and I/O blocks, functions at the
// fixed vectors (0xffffffd0..0xfffffffc), names and comments from tools/ghidra/rx113-names.txt. Safe to re-run.
//@category KP
import java.nio.file.Files;
import java.nio.file.Path;

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.CodeUnit;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.SourceType;

public class RxSetup extends GhidraScript {
	// {name, start, size, volatile}: RX113 RAM, peripheral I/O, data flash (RX113 group hardware manual, memory map)
	static final Object[][] BLOCKS = { { "ram", 0x0L, 0x10000L, false }, { "io", 0x80000L, 0x80000L, true },
		{ "dataflash", 0x100000L, 0x2000L, false }, { "io2", 0x7fc000L, 0x4000L, true } };
	static final String[] VECTORS = { "vec_privileged", "vec_access", "vec_reserved", "vec_undefined", "vec_reserved2",
		"vec_fpu", "vec_reserved3", "vec_reserved4", "vec_reserved5", "vec_reserved6", "vec_nmi", "reset" };

	@Override
	public void run() throws Exception {
		Memory mem = currentProgram.getMemory();
		for (Object[] b : BLOCKS)
			if (mem.getBlock((String) b[0]) == null) {
				MemoryBlock blk = mem.createUninitializedBlock((String) b[0], toAddr((Long) b[1]), (Long) b[2], false);
				blk.setPermissions(true, true, b[0].equals("ram"));
				blk.setVolatile((Boolean) b[3]);
			}
		for (int i = 0; i < VECTORS.length; i++) {
			Address slot = toAddr(0xffffffd0L + 4 * i);
			if (getDataAt(slot) == null)
				createDWord(slot);
			named(toAddr(getInt(slot) & 0xffffffffL), VECTORS[i], true);
		}
		// relocatable vector table (INTB = 0xfffe07c0, set by reset): 256 entries, 0 = unused
		for (int v = 0; v < 256; v++) {
			Address slot = toAddr(0xfffe07c0L + 4 * v);
			if (getDataAt(slot) == null)
				createDWord(slot);
			long h = getInt(slot) & 0xffffffffL;
			if (h != 0 && getFunctionAt(toAddr(h)) == null)
				named(toAddr(h), "isr_" + v, true);
		}
		Path names = Path.of(getScriptArgs()[0]);
		int n = 0;
		for (String line : Files.readAllLines(names)) {
			// "addr  name  [f|l]  comment": f = function, l = label (port register, variable)
			String[] p = line.strip().split("\\s+", 4);
			if (p.length < 3 || p[0].startsWith("#"))
				continue;
			Address a = toAddr(Long.decode(p[0]));
			named(a, p[1], p[2].equals("f"));
			if (p.length > 3)
				currentProgram.getListing().setComment(a, CodeUnit.PLATE_COMMENT, p[3]);
			n++;
		}
		println("RxSetup: " + n + " names");
	}

	void named(Address a, String name, boolean function) throws Exception {
		if (!function) {
			createLabel(a, name, true, SourceType.USER_DEFINED);
			return;
		}
		Function f = getFunctionAt(a);
		if (f == null) {
			disassemble(a);
			f = createFunction(a, name);
		}
		if (f != null)
			f.setName(name, SourceType.USER_DEFINED);
		else
			createLabel(a, name, true, SourceType.USER_DEFINED);
	}
}
