"""Summarize cpu-samples.bin from the Switch host with an exported symbol map."""

import argparse
import bisect
import collections
import gzip
import json
from pathlib import Path
import re
import struct

MAGIC = 0x504D5352
OUTSIDE = 0xFFFFFFFF
GUEST = re.compile(r"^(body|raw|call|fn|entry|region)_[0-9a-f]{8}")
GLUE = ("imports_dispatch", "recomp_icall", "recomp_jump", "recomp_call", "recomp_seh")
WAITS = ("svcWait", "svcSleepThread", "svcArbitrate", "svcSignalProcessWideKey")


def load_symbols(path):
    with gzip.open(path, "rt", encoding="utf-8") as source:
        metadata = json.loads(next(source))
        rows = sorted((json.loads(line) for line in source), key=lambda row: row[0])
    return metadata, [row[0] for row in rows], [row[1] for row in rows]


def read_samples(path):
    """Yield (ms, thread, weight, stack); repeats belong to the thread's previous stack."""
    data = path.read_bytes()
    magic, version, period, text_size = struct.unpack_from("<4I", data)
    if magic != MAGIC or version != 1:
        raise ValueError("Not a sample file")
    samples, last, offset = [], {}, 16
    while offset + 12 <= len(data):
        ms, thread, depth, repeat = struct.unpack_from("<IHHI", data, offset)
        offset += 12
        if offset + 4 * depth > len(data):
            break
        stack = struct.unpack_from("<%dI" % depth, data, offset)
        offset += 4 * depth
        if thread == 0xFFFF:
            print("warning: the kernel refused a sample at %d ms, result 0x%x" % (ms, repeat))
            continue
        if repeat and thread in last:
            samples.append((ms, thread, repeat, last[thread]))
        if depth:
            last[thread] = stack
            samples.append((ms, thread, 1, stack))
    return period, text_size, samples


def sample_base(text_size, metadata):
    """Early PIE builds recorded absolute addresses, whose low half still ends at the text end."""
    base = (text_size - metadata["text_size"]) & 0xFFFFFFFF if text_size > 0x10000000 else 0
    if base & 0xFFF:
        raise ValueError("The symbol map belongs to another NRO")
    return base


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("samples", type=Path)
    parser.add_argument("--symbols", type=Path, required=True)
    parser.add_argument("--from", dest="start", type=float, default=0, help="seconds after start")
    parser.add_argument("--to", dest="end", type=float, default=float("inf"))
    parser.add_argument("--thread", type=int, help="only this sample thread id")
    parser.add_argument("--window", type=float, default=30, help="seconds per timeline row")
    parser.add_argument("--top", type=int, default=30)
    parser.add_argument("--folded", type=Path, help="also write folded stacks for flame graphs")
    args = parser.parse_args()
    metadata, offsets, names = load_symbols(args.symbols)
    period, text_size, samples = read_samples(args.samples)
    base = sample_base(text_size, metadata)
    cache = {}

    def name(address, adjust):
        if address == OUTSIDE:
            return "[outside]"
        key = ((address - base) & 0xFFFFFFFF) - adjust
        if key not in cache:
            index = bisect.bisect_right(offsets, key) - 1
            cache[key] = names[index] if index >= 0 else "[header]"
        return cache[key]

    def frames(stack):
        result = [name(stack[0], 0)]
        for position, address in enumerate(stack[1:]):
            function = name(address, 4)
            # A stale link register names the function itself or its frame's caller again.
            if position == 0 and (function == result[0] or
                                  len(stack) > 2 and function == name(stack[2], 4)):
                continue
            result.append(function)
        return result

    resolved = {}
    leaf, inclusive, folded = (collections.Counter() for _ in range(3))
    threads, timeline = collections.Counter(), collections.defaultdict(collections.Counter)
    total = 0
    for ms, thread, weight, stack in samples:
        if not args.start * 1000 <= ms < args.end * 1000:
            continue
        if stack not in resolved:
            resolved[stack] = frames(stack)
        stack_names = resolved[stack]
        waiting = any(stack_names[0].startswith(prefix) for prefix in WAITS)
        threads[thread, "waiting" if waiting else "running"] += weight
        if args.thread is not None and thread != args.thread or waiting:
            continue
        total += weight
        leaf[stack_names[0]] += weight
        for function in set(stack_names):
            inclusive[function] += weight
        guest = next((i for i, f in enumerate(stack_names) if GUEST.match(f)), len(stack_names))
        host = [f for f in stack_names[:guest] if not f.startswith(GLUE)]
        kind = host[-1] if host else "guest" if guest == 0 else "dispatch"
        timeline[int(ms / 1000 / args.window)][kind] += weight
        folded[";".join(reversed(stack_names))] += weight
    if text_size - base != metadata["text_size"] and not base:
        print("warning: text sizes differ, the symbol map may belong to another NRO")
    print("period %d ms, %d running samples = %.1f s" % (period, total, total * period / 1000))
    for thread in sorted({key[0] for key in threads}):
        print("thread %d: running %.1f s, waiting %.1f s" % (
            thread, threads[thread, "running"] * period / 1000,
            threads[thread, "waiting"] * period / 1000))
    for title, counter in (("self", leaf), ("inclusive", inclusive)):
        print("\n" + title)
        for function, count in counter.most_common(args.top):
            print("%6.2f%% %s" % (100 * count / max(total, 1), function[:140]))
    print("\ntimeline (guest code, then host functions called by the guest)")
    for window in sorted(timeline):
        row = timeline[window]
        count = sum(row.values())
        print("%6.0f s %5.1f s run: %s" % (window * args.window, count * period / 1000, ", ".join(
            "%s %.0f%%" % (kind[:48], 100 * n / count) for kind, n in row.most_common(5))))
    if args.folded:
        args.folded.write_text("".join("%s %d\n" % row for row in folded.items()),
                               encoding="utf-8")


if __name__ == "__main__":
    main()
