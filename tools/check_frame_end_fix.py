#!/usr/bin/env python3
"""Checks that frame_end_fix (src/core/frame_end_patch.h) finds its loop once in each game exe given, with the game's
bytes at the place it changes: v1 (the 16-byte exit test) and v2 (the 89-byte walk, kPatternV2 / kGameWalk), and,
when capstone is installed, that no code jumps into the middle of those 89 bytes (a linear sweep of 0x2000 bytes
either side: weaker than walking every .pdata function, which was done by hand for 26641406 and 26737211/26820056). Run it on a new game build's exe before a release:

    python tools/check_frame_end_fix.py path/to/HalfSwordUE5-Win64-Shipping.exe [...]
"""
import pathlib
import re
import struct
import sys

HEADER = pathlib.Path(__file__).resolve().parent.parent / "src" / "core" / "frame_end_patch.h"


def constants():
    text = HEADER.read_text()
    pattern = " ".join(re.findall(r'"([0-9A-F? ]+)"', text.split("kPattern =", 1)[1].split(";", 1)[0]))
    offset = int(re.search(r"kOffset = (0x[0-9A-Fa-f]+)", text).group(1), 16)
    game = bytes(int(x, 16) for x in re.search(r"kGame\[kSize\] = \{([^}]*)\}", text).group(1).split(","))
    return pattern.split(), offset, game


def tokens_of(text, name):
    body = text.split(name + " =", 1)[1].split(";", 1)[0]
    return " ".join(re.findall(r'"([0-9A-F? ]+)"', body)).split()


def regex(tokens):
    return re.compile(b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in tokens), re.S)


def inward_branches(text, rva, start, size):
    """Branches from outside [start, start+size) that land inside it, past its first byte. None: capstone missing."""
    try:
        import capstone
    except ImportError:
        return None
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
    lo, hi = max(0, start - 0x2000), min(len(text), start + size + 0x2000)
    found = []
    for ins in md.disasm(text[lo:hi], rva + lo):
        if ins.mnemonic.startswith("j") or ins.mnemonic == "call":
            try:
                target = int(ins.op_str, 16)
            except ValueError:
                continue
            inside = rva + start < target < rva + start + size
            source_inside = rva + start <= ins.address < rva + start + size
            if inside and not source_inside:
                found.append((ins.address, target))
    return found


def text_section(data):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    count = struct.unpack_from("<H", data, pe + 6)[0]
    table = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(count):
        s = table + i * 40
        if data[s:s + 8].rstrip(b"\0") == b".text":
            vsize, rva, rawsize, raw = struct.unpack_from("<IIII", data, s + 8)
            return rva, data[raw:raw + min(vsize, rawsize)]
    raise SystemExit("no .text section")


def main(paths):
    tokens, offset, game = constants()
    rx = re.compile(b"".join(b"." if t == "??" else re.escape(bytes([int(t, 16)])) for t in tokens), re.S)
    bad = 0
    for p in paths:
        rva, text = text_section(pathlib.Path(p).read_bytes())
        hits = [m.start() for m in rx.finditer(text)]
        ok = len(hits) == 1 and text[hits[0] + offset:hits[0] + offset + len(game)] == game
        where = f"exe+0x{rva + hits[0] + offset:x}" if len(hits) == 1 else f"{len(hits)} matches"
        print(f"{'ok  ' if ok else 'FAIL'} v1 {where}  {p}")
        bad += not ok
        text_h = HEADER.read_text()
        v2 = regex(tokens_of(text_h, "kPatternV2"))
        v2off = int(re.search(r"kV2Offset = (\d+)", text_h).group(1))
        v2size = int(re.search(r"kV2Size = (0x[0-9A-Fa-f]+)", text_h).group(1), 16)
        v1at = int(re.search(r"kV2V1At = (\d+)", text_h).group(1))
        game_walk = regex(tokens_of(text_h, "kGameWalk"))
        hits2 = [m.start() for m in v2.finditer(text)]
        if len(hits2) != 1:
            print(f"warn v2 {len(hits2)} matches (the mod falls back to v1)  {p}")
            continue
        at = hits2[0] + v2off
        ok2 = bool(game_walk.fullmatch(text[at:at + v2size])) and (len(hits) != 1 or at + v1at == hits[0] + offset)
        # the 89 bytes end with the iterator call then jmp back to the walk's top (EB A7): check that target
        jmp_ok = text[at + v2size - 2] == 0xEB and at + v2size + struct.unpack("b", text[at + v2size - 1:at + v2size])[0] == at
        branches = inward_branches(text, rva, at, v2size)
        ok2 = ok2 and jmp_ok and not branches
        extra = "capstone not installed: inward branches not checked" if branches is None else             ("no inward branches" if not branches else "inward: " + ", ".join(f"0x{a:x}->0x{t:x}" for a, t in branches))
        print(f"{'ok  ' if ok2 else 'FAIL'} v2 exe+0x{rva + at:x} ({extra})  {p}")
        bad += not ok2
    return 1 if bad or not paths else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
