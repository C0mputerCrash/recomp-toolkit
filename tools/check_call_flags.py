"""Prove that no arithmetic flag crosses a call, for [translate] dead_call_flags.

Follows every path from each function entry and from each return point in the
original image until all six flags are overwritten. A read on such a path means a
flag crosses the call. Prints the RET sites that must go into flag_return_sites and
fails on any other reader.
"""
import argparse
import collections
import pathlib
import re
import struct
import sys

import capstone
from capstone import x86

FLAGS = {"CF": 1, "PF": 2, "AF": 4, "ZF": 8, "SF": 16, "OF": 32}
ALL = 63
COMPARES = ("fcomi", "fucomi", "fcompi", "fucompi")
SHIFTS = {"shl", "shr", "sar", "sal", "rol", "ror", "rcl", "rcr", "shld", "shrd"}
PATH_LIMIT = 4000


class Image:
    def __init__(self, path):
        self.data = path.read_bytes()
        pe = struct.unpack_from("<I", self.data, 60)[0]
        count = struct.unpack_from("<H", self.data, pe + 6)[0]
        optional = struct.unpack_from("<H", self.data, pe + 20)[0]
        self.base = struct.unpack_from("<I", self.data, pe + 24 + 28)[0]
        self.sections = [struct.unpack_from("<IIII", self.data, pe + 24 + optional + 40 * i + 8)
                         for i in range(count)]
        self.decoder = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
        self.decoder.detail = True
        self.cache = {}

    def decode(self, address):
        if address not in self.cache:
            self.cache[address] = self._decode(address)
        return self.cache[address]

    def _decode(self, address):
        rva = address - self.base
        for _, start, size, raw in self.sections:
            if start <= rva < start + size:
                code = self.data[raw + rva - start:raw + rva - start + 16]
                break
        else:
            return None
        insn = next(self.decoder.disasm(code, address, 1), None)
        if insn is None:
            return None
        name = insn.mnemonic
        reads = writes = 0
        for flag, bit in FLAGS.items():
            if insn.eflags & getattr(x86, "X86_EFLAGS_TEST_" + flag):
                reads |= bit
            for kind in ("MODIFY_", "RESET_", "SET_", "UNDEFINED_"):
                if insn.eflags & getattr(x86, "X86_EFLAGS_" + kind + flag, 0):
                    writes |= bit
        if x86.X86_GRP_FPU in insn.groups and not name.startswith("fcmov"):
            reads = writes = 0
        if name == "test" or name.startswith(COMPARES):
            # Capstone reports no flags for TEST mem, reg and FCOMI.
            reads, writes = 0, ALL
        if name.startswith("rep") or (name in SHIFTS and insn.op_str.endswith("cl")):
            writes = 0
        jump = name[0] == "j" or name.startswith("loop")
        target = None
        if insn.operands and insn.operands[0].type == x86.X86_OP_IMM and (jump or name == "call"):
            target = insn.operands[0].imm
        if name == "call":
            kind = "call"
        elif name.startswith("ret"):
            kind = "ret"
        elif name == "jmp":
            kind = "jmp"
        elif jump:
            kind = "branch"
        elif name in ("int3", "int", "hlt", "ud2"):
            kind = "trap"
        else:
            kind = "plain"
            if name.startswith("pushf") or name == "lahf":
                reads = ALL
        return insn.size, kind, reads, writes, target

    def readers(self, start, returns=None):
        """Flag readers reachable from start; None in the result marks an unknown path."""
        pending = [(start, ALL)]
        seen = {}
        found = set()
        while pending:
            address, live = pending.pop()
            if seen.get(address, 0) | live == seen.get(address, 0):
                continue
            seen[address] = seen.get(address, 0) | live
            insn = self.decode(address)
            if insn is None or len(seen) > PATH_LIMIT:
                found.add(None)
                continue
            size, kind, reads, writes, target = insn
            if kind == "ret" and returns is not None:
                returns.add(address)
            if reads & live and returns is None:
                found.add(address)
            if returns is None:
                live &= ~writes & ~reads
            if not live or kind in ("ret", "trap") or (kind == "call" and returns is None):
                continue
            if kind in ("jmp", "branch") and target is not None:
                pending.append((target, live))
            if kind != "jmp":
                pending.append((address + size, live))
        return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=pathlib.Path)
    parser.add_argument("generated", type=pathlib.Path, help="generated C of the main image")
    args = parser.parse_args()
    image = Image(args.image)
    addresses, functions = set(), set()
    for path in args.generated.glob("chunk_*.c"):
        text = path.read_text(encoding="latin1")
        addresses.update(int(a, 16) for a in re.findall(r"^// ([0-9a-f]{8})  ", text, re.M))
        functions.update(int(a, 16) for a in re.findall(r"\bvoid raw_([0-9a-f]{8})\(X86 \*c\) \{", text))
    calls = {}
    for address in addresses:
        insn = image.decode(address)
        if insn and insn[1] == "call":
            calls[address] = insn
            if insn[4] is not None:
                functions.add(insn[4])
    if not calls or not functions:
        sys.exit("no calls found in %s" % args.generated)
    helpers = collections.defaultdict(list)
    failures = []
    resumed = set()
    for address, insn in sorted(calls.items()):
        found = image.readers(address + insn[0])
        if not found:
            continue
        if None in found or insn[4] is None:
            failures.append("call %08x: unresolved reader" % address)
            continue
        helpers[insn[4]].append(address)
        resumed.add(address + insn[0])
    for address in sorted(functions - resumed):
        if image.readers(address):
            failures.append("entry %08x: flag read before written" % address)
    print("%d calls, %d entries, %d flag-returning functions" % (len(calls), len(functions), len(helpers)))
    sites = set()
    for target, callers in helpers.items():
        returns = set()
        image.readers(target, returns)
        sites |= returns
        print("  %08x returns flags to %s" % (target, ", ".join("%08x" % c for c in callers)))
    print("flag_return_sites = [%s]" % ", ".join("0x%08x" % s for s in sorted(sites)))
    for failure in failures:
        print(failure)
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
