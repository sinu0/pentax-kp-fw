// After analysis: pseudo-C for every function into <out>/<Class>/<func>_<addr>.c
// (unnamed: <out>/_unnamed/<1 MB range>/FUN_<addr>.c, global names: <out>/_global/), <out>/index.tsv and
// <out>/strings.tsv (every C string a function references, from Ghidra's constant propagation).
//@category KP
import java.io.PrintWriter;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.TreeSet;

import generic.concurrent.GThreadPool;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.decompiler.parallel.DecompilerCallback;
import ghidra.app.decompiler.parallel.ParallelDecompiler;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.ReferenceManager;
import ghidra.program.model.symbol.SourceType;
import ghidra.util.task.TaskMonitor;

public class KpExport extends GhidraScript {
	static final int THREADS = 12; // one native decompiler process each; keeps RAM use moderate

	@Override
	public void run() throws Exception {
		Path out = Path.of(getScriptArgs()[0]);
		List<Function> funcs = new ArrayList<>();
		currentProgram.getFunctionManager().getFunctions(true).forEach(funcs::add);
		GThreadPool.getSharedThreadPool("Parallel Decompiler").setMaxThreadCount(THREADS);

		long t0 = System.currentTimeMillis();
		DecompilerCallback<Boolean> cb = new DecompilerCallback<>(currentProgram, d -> {
			d.toggleCCode(true);
			d.toggleSyntaxTree(false);
		}) {
			@Override
			public Boolean process(DecompileResults r, TaskMonitor m) throws Exception {
				Function f = r.getFunction();
				boolean ok = r.decompileCompleted();
				String c = ok ? r.getDecompiledFunction().getC()
						: "/* decompile failed: " + r.getErrorMessage() + " */\n";
				Path p = out.resolve(relPath(f));
				Files.createDirectories(p.getParent());
				Files.writeString(p, "// " + f.getName(true) + " @ " + f.getEntryPoint() + "\n" + c);
				return ok;
			}
		};
		cb.setTimeout(60);
		List<Boolean> res = ParallelDecompiler.decompileFunctions(cb, funcs, monitor);
		cb.dispose();
		long failed = res.stream().filter(ok -> !ok).count();

		try (PrintWriter w = new PrintWriter(Files.newBufferedWriter(out.resolve("index.tsv")))) {
			w.println("addr\tname\tsize\tcallers\tfile");
			for (Function f : funcs)
				w.printf("%s\t%s\t%d\t%d\t%s%n", f.getEntryPoint(), f.getName(true), f.getBody().getNumAddresses(),
					f.getCallingFunctions(monitor).size(), relPath(f));
		}
		ReferenceManager rm = currentProgram.getReferenceManager();
		try (PrintWriter w = new PrintWriter(Files.newBufferedWriter(out.resolve("strings.tsv")))) {
			w.println("func\tname\tstr_addr\ttext");
			for (Function f : funcs) {
				TreeSet<Address> seen = new TreeSet<>();
				for (Address from : rm.getReferenceSourceIterator(f.getBody(), true))
					for (Reference r : rm.getReferencesFrom(from))
						seen.add(r.getToAddress());
				for (Address to : seen) {
					String s = cstr(to);
					if (s != null)
						w.printf("%s\t%s\t%s\t%s%n", f.getEntryPoint(), f.getName(true), to, s);
				}
			}
		}
		println(String.format("KpExport: %d functions, %d failed/timed out, %.0f s", funcs.size(), failed,
			(System.currentTimeMillis() - t0) / 1000.0));
	}

	/** Printable NUL-terminated string of 4..200 chars at a, escaped for TSV, else null. */
	String cstr(Address a) {
		Memory mem = currentProgram.getMemory();
		if (!a.isMemoryAddress() || !mem.contains(a))
			return null;
		StringBuilder sb = new StringBuilder();
		try {
			for (int i = 0; i < 200; i++) {
				int c = mem.getByte(a.add(i)) & 0xff;
				if (c == 0)
					return sb.length() >= 4 ? sb.toString() : null;
				if (c == '\t' || c == '\n' || c == '\r')
					sb.append(c == '\t' ? "\\t" : c == '\n' ? "\\n" : "\\r");
				else if (c >= 0x20 && c < 0x7f)
					sb.append((char) c);
				else
					return null;
			}
		}
		catch (Exception e) { // runs off the end of a block
		}
		return null;
	}

	static String relPath(Function f) {
		String addr = f.getEntryPoint().toString();
		if (f.getSymbol().getSource() == SourceType.DEFAULT)
			return "_unnamed/" + addr.substring(0, 3) + "00000/FUN_" + addr + ".c";
		String dir = f.getParentNamespace().isGlobal() ? "_global" : safe(f.getParentNamespace().getName(true).replace("::", "/"));
		return dir + "/" + safe(f.getName()) + "_" + addr + ".c";
	}

	static String safe(String s) {
		return s.replaceAll("[^A-Za-z0-9_./~-]", "_").replace("..", "_");
	}
}
