import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.scalar.Scalar;
import java.io.*;

// Args: outfile disp [mustref]
// Lists instructions whose operands use the displacement `disp` (hex) in a
// memory operand ([reg + disp]), with their function; with `mustref` (hex
// address), only in functions that also reference that address (e.g. the
// game object's global, 78BC20).
public class FindDispRefs extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        PrintWriter out = new PrintWriter(new FileWriter(a[0]));
        long disp = Long.parseLong(a[1], 16);
        long must = a.length > 2 ? Long.parseLong(a[2], 16) : -1;
        Listing lst = currentProgram.getListing();
        java.util.Map<Function, Boolean> hasRef = new java.util.HashMap<>();
        InstructionIterator it = lst.getInstructions(true);
        while (it.hasNext() && !monitor.isCancelled()) {
            Instruction ins = it.next();
            String s = ins.toString();
            String needle = "0x" + Long.toHexString(disp) + "]";
            if (!s.toLowerCase().contains("+ " + needle) && !s.toLowerCase().contains("+" + needle)) continue;
            Function f = getFunctionContaining(ins.getAddress());
            if (must >= 0 && f != null) {
                Boolean h = hasRef.get(f);
                if (h == null) {
                    h = false;
                    InstructionIterator fi = lst.getInstructions(f.getBody(), true);
                    while (fi.hasNext()) {
                        Instruction x = fi.next();
                        for (int op = 0; op < x.getNumOperands() && !h; op++)
                            for (Object o : x.getOpObjects(op))
                                if ((o instanceof Address && ((Address) o).getOffset() == must) ||
                                    (o instanceof Scalar && ((Scalar) o).getUnsignedValue() == must)) h = true;
                        if (h) break;
                    }
                    hasRef.put(f, h);
                }
                if (!h) continue;
            }
            out.println(ins.getAddress() + "  " + (f == null ? "?" : f.getName()) + "  " + s);
        }
        out.close();
    }
}
