#!/usr/bin/env python3
"""Batch disassemble key Cell Stage GA functions and find cCellMode vtable in SporeGA.analysis.bin."""
import os
import struct
import pefile
import capstone

IMAGE = r"d:\DECOMPED_STUFF\spore-multiplayer\analysis\images\SporeGA.analysis.bin"
OUT_TXT = r"d:\DECOMPED_STUFF\spore-multiplayer\analysis\ga_disasm_dump.txt"

TARGETS = [
    (0x00e80980, 0x40, "cCellMode::HandleSimulationUpdate"),
    (0x00e806b0, 0x350, "SP::sUpdate (CellSimulationUpdate)"),
    (0x00e7f3a0, 0x300, "SP::sUpdateGame"),
    (0x00e552f0, 0x180, "cCellMode::Activate"),
    (0x00e7fc00, 0x120, "cCellMode::Deactivate"),
    (0x00e7fd00, 0x9b0, "SP::sLoadLevel"),
    (0x00e74a20, 0x800, "CreateCell (sCreateCell)"),
    (0x00e4ef40, 0x100, "SP_sDestroyCell"),
    (0x00e7a190, 0x350, "MasterPerCellDispatch"),
    (0x00e6f5b0, 0x150, "CritterSync (AvatarCellUpdate)"),
    (0x00e6eec0, 0x600, "StepCell (CellMotionStep)"),
    (0x00e7d370, 0x420, "SP::sUpdateActiveBlocks"),
    (0x00e7a4a0, 0x400, "CellDeathHandler"),
    (0x00e7d880, 0x320, "SP::sEaten"),
    (0x00e7b0a0, 0x200, "AttachEatLeakInteraction"),
    (0x00b722e0, 0x40, "cSPObjectPoolT::GetSafe"),
    (0x00b72320, 0x40, "cSPObjectPoolT::Get"),
    (0x00b72340, 0x40, "cSPObjectPoolT::Next"),
    (0x00b72370, 0x60, "cSPObjectPoolT::Free"),
    (0x00e310c0, 0x40, "cSPObjectPoolT::Begin"),
    (0x00e7ba30, 0x300, "cCellMessageDispatcher (head)"),
]


def main():
    pe = pefile.PE(IMAGE)
    img = pe.get_memory_mapped_image()
    base = pe.OPTIONAL_HEADER.ImageBase
    relocs = set()
    for blk in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for e in blk.entries:
            if e.type == 3:
                relocs.add(e.rva + base)

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True

    with open(OUT_TXT, "w", encoding="utf-8") as out:
        # 1. Search for cCellMode vtable by finding pointer to HandleSimulationUpdate (0x00e80980) in .rdata
        rdata = [s for s in pe.sections if s.Name.startswith(b".rdata")][0]
        rstart = base + rdata.VirtualAddress
        rend = rstart + rdata.Misc_VirtualSize
        out.write("=== cCellMode vtable candidates ===\n")
        target_bytes = struct.pack("<I", 0x00e80980)
        off = 0
        rdata_bytes = bytes(img[rdata.VirtualAddress:rdata.VirtualAddress + rdata.Misc_VirtualSize])
        while True:
            idx = rdata_bytes.find(target_bytes, off)
            if idx == -1:
                break
            va = rstart + idx
            if va in relocs:
                # Print 16 slots back (slot 15 is HandleSimulationUpdate, so slot 0 is va - 15*4)
                vt_start = va - 15 * 4
                out.write(f"Match for 0x00e80980 at 0x{va:08x} -> vtable candidate at 0x{vt_start:08x}:\n")
                for slot in range(18):
                    sva = vt_start + slot * 4
                    fn = struct.unpack_from("<I", img, sva - base)[0]
                    is_rel = sva in relocs
                    out.write(f"  slot {slot:2d} (+0x{slot*4:02x}): 0x{fn:08x} (rel={is_rel})\n")
            off = idx + 1

        # 2. Disassemble target functions
        for va, max_b, name in TARGETS:
            out.write(f"\n==================== {name} @ 0x{va:08x} ====================\n")
            code = bytes(img[va - base:va - base + max_b])
            max_tgt = va
            for insn in md.disasm(code, va):
                rel_marks = []
                for o in range(insn.size):
                    if insn.address + o in relocs:
                        val = struct.unpack_from("<I", img, insn.address + o - base)[0]
                        rel_marks.append(f"rel@+{o}=0x{val:08x}")
                if insn.mnemonic.startswith("j"):
                    for op in insn.operands:
                        if op.type == capstone.x86.X86_OP_IMM and va <= op.imm < va + max_b:
                            if op.imm > max_tgt:
                                max_tgt = op.imm
                rm = ("  ; " + ", ".join(rel_marks)) if rel_marks else ""
                out.write(f"0x{insn.address:08x}: {insn.mnemonic:<8} {insn.op_str}{rm}\n")
                if insn.mnemonic in ("ret", "retn") and insn.address >= max_tgt:
                    break
                if insn.mnemonic == "int3":
                    break

    print(f"Wrote {OUT_TXT} ({os.path.getsize(OUT_TXT)} bytes)")


if __name__ == "__main__":
    main()
