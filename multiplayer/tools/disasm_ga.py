#!/usr/bin/env python3
"""Fast x86 disassembly & relocation inspection for SporeGA.analysis.bin using pefile + capstone."""
import sys
import struct
import pefile
import capstone

IMAGE = r"d:\DECOMPED_STUFF\spore-multiplayer\analysis\images\SporeGA.analysis.bin"


def load_image(path=IMAGE):
    pe = pefile.PE(path)
    img = pe.get_memory_mapped_image()
    base = pe.OPTIONAL_HEADER.ImageBase
    relocs = set()
    for blk in getattr(pe, "DIRECTORY_ENTRY_BASERELOC", []):
        for e in blk.entries:
            if e.type == 3:
                relocs.add(e.rva + base)
    return pe, img, base, relocs


def disasm_va(img, base, relocs, start_va, max_bytes=0x400, stop_on_ret=False):
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
    md.detail = True
    off = start_va - base
    code = bytes(img[off:off + max_bytes])
    lines = []
    max_target = start_va
    for insn in md.disasm(code, start_va):
        rel_marks = []
        for o in range(insn.size):
            if insn.address + o in relocs:
                val = struct.unpack_from("<I", img, insn.address + o - base)[0]
                rel_marks.append(f"rel@+{o}=0x{val:08x}")
        # Track intra-function jump targets to know end of function
        if insn.mnemonic.startswith("j"):
            for op in insn.operands:
                if op.type == capstone.x86.X86_OP_IMM:
                    if start_va <= op.imm < start_va + max_bytes:
                        if op.imm > max_target:
                            max_target = op.imm
        rm = ("  ; " + ", ".join(rel_marks)) if rel_marks else ""
        lines.append(f"0x{insn.address:08x}: {insn.mnemonic:<8} {insn.op_str}{rm}")
        if stop_on_ret and insn.mnemonic in ("ret", "retn") and insn.address >= max_target:
            break
        if insn.mnemonic == "int3":
            break
    return lines


def main():
    if len(sys.argv) < 2:
        print("usage: disasm_ga.py <va_hex> [max_bytes]")
        sys.exit(1)
    va = int(sys.argv[1], 16)
    max_b = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0x400
    _pe, img, base, relocs = load_image()
    for line in disasm_va(img, base, relocs, va, max_b, stop_on_ret=(len(sys.argv) <= 2)):
        print(line)


if __name__ == "__main__":
    main()
