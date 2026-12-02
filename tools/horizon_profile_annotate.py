#!/usr/bin/env python3
# SPDX-FileCopyrightText: Azahar Emulator Project
# Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-3.0-or-later

"""Annotates a Dekopon Switch sampling profile report for reading.

Usage: horizon_profile_annotate.py profile-....txt [--elf build/switch/bin/Release/citra_switch.elf]
"""

import argparse
import collections
import os
import re
import subprocess
import sys

DEVKITA64_BIN = "/opt/devkitpro/devkitA64/bin"
MODULE_LABEL = re.compile(r"\bm:([0-9a-f]+)\b")
SELF_LINE = re.compile(r"^\s+([0-9.]+)%\s+(\d+)\s+(\S+)$")


def tool(name):
    path = os.path.join(DEVKITA64_BIN, "aarch64-none-elf-" + name)
    return path if os.path.exists(path) else "aarch64-none-elf-" + name


def symbolize(elf, offsets):
    if not offsets:
        return {}
    ordered = sorted(offsets)
    result = subprocess.run([tool("addr2line"), "-f", "-C", "-e", elf],
                            input="\n".join(hex(o) for o in ordered),
                            capture_output=True, text=True, check=True)
    lines = result.stdout.splitlines()
    names = {}
    for i, offset in enumerate(ordered):
        name = lines[2 * i] if 2 * i < len(lines) else "??"
        names[offset] = name if name != "??" else "?"
    return names


def annotate(lines, names):
    out = []
    in_self = False
    by_function = collections.Counter()
    total = 0

    def flush_self():
        if not by_function:
            return
        out.append("Self samples by C++ function:")
        for name, count in by_function.most_common():
            out.append(f"  {100.0 * count / total:5.2f}%  {count:7}  {name}")

    for line in lines:
        if line.startswith("Self PCs while running"):
            in_self, total = True, 0
            by_function.clear()
        elif in_self:
            m = SELF_LINE.match(line)
            if m:
                count = int(m.group(2))
                total += count
                label = MODULE_LABEL.fullmatch(m.group(3))
                if label:
                    by_function[names.get(int(label.group(1), 16), "?")] += count
            else:
                flush_self()
                in_self = False

        out.append(MODULE_LABEL.sub(lambda m: f"m:{m.group(1)}<{names.get(int(m.group(1), 16), '?')}>", line))

    if in_self:
        flush_self()
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("report")
    parser.add_argument("--elf", default="build/switch/bin/Release/citra_switch.elf",
                        help="the citra_switch.elf matching the NRO that produced the report")
    args = parser.parse_args()

    with open(args.report, encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()

    offsets = {int(m.group(1), 16) for line in lines for m in MODULE_LABEL.finditer(line)}
    names = symbolize(args.elf, offsets)
    sys.stdout.write("\n".join(annotate(lines, names)) + "\n")


if __name__ == "__main__":
    main()
