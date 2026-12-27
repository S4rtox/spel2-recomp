// Clean-room Frida indirect-call/jump target RVA logger for Spel2.exe.
//
// Policy: contains ONLY image bounds/addresses and instrumentation logic.
// Zero game bytes, zero disassembly dumps, zero proprietary assets.
//
// Usage (inside Wine/Proton via scripts/capture_icalls.sh):
//   frida-inject.exe -f "Z:\path\to\Spel2.exe" -s "Z:\workspace\scripts\frida\capture_icalls.js"
//   frida-inject.exe -n Spel2.exe -s "Z:\workspace\scripts\frida\capture_icalls.js"
//
// Optional environment variable:
//   SPEL2_ICALL_OUT  Output file path for sorted unique 0x%08X RVAs
//                    (default: Z:\workspace\build\icalls\raw_capture.txt).

"use strict";

const IMAGE_SIZE = 0x22e73000;
const CODE_RVA_LO = 0x227e7ee0;
const CODE_RVA_HI = 0x22d089d7;
const BITMAP_END_RVA = 0x22d09000;
const BITMAP_BITS = BITMAP_END_RVA - CODE_RVA_LO;
const BITMAP_WORDS = (BITMAP_BITS + 31) >>> 5;
const BITMAP_BYTES = BITMAP_WORDS * 4;
const DEFAULT_OUT = "Z:\\workspace\\build\\icalls\\raw_capture.txt";

function findSpel2Module() {
  let mod = Process.findModuleByName("Spel2.exe");
  if (mod !== null) return mod;
  const mods = Process.enumerateModules();
  for (const m of mods) {
    if (m.size === IMAGE_SIZE || m.name.toLowerCase() === "spel2.exe") {
      return m;
    }
  }
  return null;
}

function getEnv(name) {
  try {
    const getenvPtr = Module.findGlobalExportByName("getenv");
    if (getenvPtr === null) return null;
    const getenv = new NativeFunction(getenvPtr, "pointer", ["pointer"]);
    const res = getenv(Memory.allocUtf8String(name));
    if (res.isNull()) return null;
    return res.readUtf8String();
  } catch (_) {
    return null;
  }
}

function main() {
  const mod = findSpel2Module();
  if (mod === null) {
    console.error("[capture_icalls] ERROR: Spel2.exe module not found");
    return;
  }

  const base = mod.base;
  const codeLo = base.add(CODE_RVA_LO);
  const codeHi = base.add(CODE_RVA_HI);
  const outPath = getEnv("SPEL2_ICALL_OUT") || DEFAULT_OUT;

  console.log(
    `[capture_icalls] Attached Spel2.exe base=${base} size=0x${mod.size.toString(16)} ` +
      `code=${codeLo}..${codeHi} out=${outPath}`
  );

  const bitmapMem = Memory.alloc(BITMAP_BYTES);
  const slotsMem = Memory.alloc(256 * 16); // { uint64_t tid; uint64_t pending; }
  const k32 = Process.findModuleByName("kernel32.dll");
  const getTidPtr = k32 !== null ? k32.findExportByName("GetCurrentThreadId") : null;
  if (getTidPtr === null) {
    console.error("[capture_icalls] ERROR: kernel32.dll!GetCurrentThreadId not found");
    return;
  }

  const cmSource = `
    #include <gum/gumdefs.h>
    #include <stdint.h>

    #define MAX_SLOTS 256u
    #define BITMAP_WORDS ${BITMAP_WORDS}u

    typedef struct {
      uint64_t tid;
      uint64_t pending;
    } ThreadSlot;

    typedef uint32_t (*GetCurrentThreadIdFn)(void);

    static ThreadSlot *slots = (ThreadSlot *)0x${slotsMem.toString(16)};
    static uint32_t *bitmap = (uint32_t *)0x${bitmapMem.toString(16)};
    static GetCurrentThreadIdFn get_tid = (GetCurrentThreadIdFn)0x${getTidPtr.toString(16)};
    static const uint64_t code_lo = 0x${codeLo.toString(16)}ULL;
    static const uint64_t code_hi = 0x${codeHi.toString(16)}ULL;

    static uint32_t slot_index(uint64_t tid) {
      uint32_t h = (uint32_t)((tid ^ (tid >> 16)) * 0x45d9f3bu) & (MAX_SLOTS - 1u);
      for (uint32_t i = 0; i < MAX_SLOTS; i++) {
        uint32_t idx = (h + i) & (MAX_SLOTS - 1u);
        uint64_t cur = slots[idx].tid;
        if (cur == tid) return idx;
        if (cur == 0) {
          if (__sync_bool_compare_and_swap(&slots[idx].tid, 0, tid))
            return idx;
          if (slots[idx].tid == tid) return idx;
        }
      }
      return h;
    }

    static inline uint64_t current_tid_key(const GumCpuContext *ctx) {
      (void)ctx;
      return (uint64_t)get_tid() | 1ULL;
    }

    void mark_indirect(GumCpuContext *ctx) {
      uint32_t idx = slot_index(current_tid_key(ctx));
      slots[idx].pending = 1;
    }

    void on_block(GumCpuContext *ctx) {
      uint32_t idx = slot_index(current_tid_key(ctx));
      if (!slots[idx].pending) return;
      slots[idx].pending = 0;
      uint64_t rip = ctx->rip;
      if (rip >= code_lo && rip < code_hi) {
        uint32_t off = (uint32_t)(rip - code_lo);
        uint32_t word = off >> 5;
        if (word < BITMAP_WORDS) {
          uint32_t mask = 1u << (off & 31u);
          __sync_fetch_and_or(&bitmap[word], mask);
        }
      }
    }
  `;

  const cm = new CModule(cmSource);
  const onBlockPtr = cm.on_block;
  const markIndirectPtr = cm.mark_indirect;

  const followed = new Set();
  const captured = new Set();

  function isRipMemIat(insn) {
    if (!insn.operands || insn.operands.length < 1) return false;
    const op0 = insn.operands[0];
    return op0.type === "mem" && op0.value && op0.value.base === "rip";
  }

  function followThread(tid) {
    if (followed.has(tid)) return;
    followed.add(tid);
    try {
      Stalker.follow(tid, {
        transform(iterator) {
          let insn = iterator.next();
          if (insn === null) return;
          iterator.putCallout(onBlockPtr);
          do {
            const addr = insn.address;
            if (addr.compare(codeLo) >= 0 && addr.compare(codeHi) < 0) {
              const mn = insn.mnemonic;
              if (mn === "call" || mn === "jmp") {
                const op0 = insn.operands && insn.operands[0];
                if (op0 && op0.type !== "imm" && !isRipMemIat(insn)) {
                  iterator.putCallout(markIndirectPtr);
                }
              }
            }
            iterator.keep();
            insn = iterator.next();
          } while (insn !== null);
        },
      });
    } catch (e) {
      followed.delete(tid);
    }
  }

  function scanThreads() {
    const threads = Process.enumerateThreads();
    for (const t of threads) {
      followThread(t.id);
    }
  }

  function flushBitmap() {
    let added = 0;
    const words = new Uint32Array(bitmapMem.readByteArray(BITMAP_BYTES));
    for (let w = 0; w < BITMAP_WORDS; w++) {
      let val = words[w];
      if (val === 0) continue;
      for (let b = 0; b < 32; b++) {
        if ((val & (1 << b)) !== 0) {
          const rva = CODE_RVA_LO + (w << 5) + b;
          if (!captured.has(rva)) {
            captured.add(rva);
            added++;
          }
        }
      }
    }
    if (added === 0) return;

    const sorted = Array.from(captured).sort((a, b) => a - b);
    const lines = [
      "# Raw Frida indirect-call/jump target RVAs for Spel2.exe",
      `# Total captured: ${sorted.length}`,
      ...sorted.map((rva) => "0x" + rva.toString(16).toUpperCase().padStart(8, "0")),
    ];
    try {
      const f = new File(outPath, "w");
      f.write(lines.join("\n") + "\n");
      f.flush();
      f.close();
      console.log(`[capture_icalls] Flushed ${sorted.length} unique RVAs (+${added}) -> ${outPath}`);
    } catch (e) {
      console.error(`[capture_icalls] File write failed (${e}); logging new RVAs to stdout`);
      for (const rva of sorted) {
        console.log("[ICALL] 0x" + rva.toString(16).toUpperCase().padStart(8, "0"));
      }
    }
  }

  scanThreads();
  setInterval(scanThreads, 1000);
  setInterval(flushBitmap, 2000);

  rpc.exports = {
    flush() {
      flushBitmap();
      return captured.size;
    },
    count() {
      return captured.size;
    },
  };
}

main();
