// Split Spel2.exe's .text section at the real code start VA before
// auto-analysis so Ghidra does not spend hours analyzing the ~579 MiB
// embedded asset container prefix.
//
// Usage (-preScript):
//   PrepareSpel2Code.java <code_start_va_hex>
//@category Recomp

import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryBlock;

public class PrepareSpel2Code extends GhidraScript {
  @Override
  protected void run() throws Exception {
    String[] args = getScriptArgs();
    if (args.length < 1) {
      throw new IllegalArgumentException("Expected <code_start_va_hex> argument");
    }
    long splitVal = Long.parseUnsignedLong(args[0].replaceFirst("^0[xX]", ""), 16);
    Memory mem = currentProgram.getMemory();
    MemoryBlock text = mem.getBlock(".text");
    if (text == null) {
      throw new IllegalStateException("Memory block '.text' not found");
    }
    Address splitAddr = toAddr(splitVal);
    if (splitAddr.compareTo(text.getStart()) <= 0 || splitAddr.compareTo(text.getEnd()) >= 0) {
      throw new IllegalArgumentException(
          "Split address " + splitAddr + " is outside .text (" + text.getStart() + ".." + text.getEnd() + ")");
    }
    println("PrepareSpel2Code: splitting .text at " + splitAddr);
    mem.split(text, splitAddr);
    MemoryBlock assets = mem.getBlock(text.getStart());
    assets.setName(".assets");
    assets.setExecute(false);
    assets.setWrite(false);
    MemoryBlock code = mem.getBlock(splitAddr);
    code.setName(".text");
    code.setExecute(true);
    code.setWrite(false);
    println("PrepareSpel2Code: .assets = " + assets.getStart() + ".." + assets.getEnd()
        + " (" + assets.getSize() + " bytes, exec=" + assets.isExecute() + ")");
    println("PrepareSpel2Code: .text   = " + code.getStart() + ".." + code.getEnd()
        + " (" + code.getSize() + " bytes, exec=" + code.isExecute() + ")");
  }
}
