import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import java.io.*;

// Args: outfile addr1 addr2 ...   (hex)
// For each: the disassembly of the function containing addr, with bytes.
public class DisasmFunc extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(a[0]));
        for (int i = 1; i < a.length; i++) {
            Function f = getFunctionContaining(toAddr(Long.parseLong(a[i], 16)));
            out.println("==== " + a[i] + " -> " + (f == null ? "NO FUNCTION" : f.getName()));
            if (f == null) continue;
            InstructionIterator it = currentProgram.getListing().getInstructions(f.getBody(), true);
            while (it.hasNext()) {
                Instruction ins = it.next();
                StringBuilder b = new StringBuilder();
                for (byte x : ins.getBytes()) b.append(String.format("%02x", x & 0xff));
                out.println(ins.getAddress() + "  " + String.format("%-16s", b) + "  " + ins);
            }
        }
        out.close();
    }
}
