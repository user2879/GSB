#!/usr/bin/env python3
"""Generate deterministic dispatch batches for functional and scale checks."""

from __future__ import annotations

import argparse
import hashlib
import math
from pathlib import Path


def payload_for(index: int) -> bytes:
    # Four required boundary classes: empty, one byte, repeated bytes, and
    # ordinary 4..64 byte records. Index 0 is the empty body, index 1 is a
    # single byte, and the remaining sizes deliberately repeat consecutively.
    sizes = (0, 1, 4, 4, 8, 8, 16, 32, 48, 64)
    size = sizes[index % len(sizes)]
    if size == 0:
        return b""
    if size == 1:
        return bytes((index & 0xFF,))
    seed = (index * 1315423911 + 0x9E3779B9) & 0xFFFFFFFF
    return bytes(((seed >> ((i % 4) * 8)) + i) & 0xFF for i in range(size))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--instructions", type=int, required=True)
    parser.add_argument("--channels", type=int, default=8)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--notices", type=Path)
    parser.add_argument("--notice-count", type=int, default=0)
    parser.add_argument("--tag-base", type=int, default=1)
    parser.add_argument("--tag-step", type=int, default=1)
    parser.add_argument("--shuffle-tags", action="store_true")
    parser.add_argument("--seed", type=int, default=20261212)
    args = parser.parse_args()
    if args.instructions <= 0 or not (1 <= args.channels <= 256):
        parser.error("instructions must be positive and channels must be in 1..256")

    args.out.parent.mkdir(parents=True, exist_ok=True)
    permutation_step = None
    if args.shuffle_tags:
        for candidate in (5, 7, 11, 13, 17, 19, 23, 29):
            if math.gcd(candidate, args.instructions) == 1:
                permutation_step = candidate
                break
        if permutation_step is None:
            parser.error("cannot construct a unique tag permutation for this size")
    with args.out.open("wb", buffering=4 << 20) as output:
        output.write(f"# channels={args.channels}\n".encode())
        for index in range(args.instructions):
            payload = payload_for(index)
            tag_index = index
            if args.shuffle_tags:
                tag_index = (index * permutation_step + args.seed) % args.instructions
            tag = args.tag_base + tag_index * args.tag_step
            channel = index % args.channels
            timeout = 1 + (index % 8)
            encoded = payload.hex().encode() if payload else b"-"
            output.write(
                f"{channel}\t{tag}\t{timeout}\t{len(payload)}\t".encode()
                + encoded
                + b"\n"
            )

    if args.notices is not None:
        args.notices.parent.mkdir(parents=True, exist_ok=True)
        with args.notices.open("w", encoding="utf-8", newline="\n") as notices:
            notices.write("# announce_seq channel target_order truncate_pos\n")
            for i in range(args.notice_count):
                channel = (i * 7 + 3) % args.channels
                target = max(2, args.instructions // (args.channels + 1) * (i + 1))
                target = min(target, args.instructions)
                target += (channel - ((target - 1) % args.channels) + args.channels) % args.channels
                if target > args.instructions:
                    target -= args.channels
                # Make every third notice intentionally point beyond the target
                # body so the diagnostic path is exercised as well.
                truncate = 65 if i % 3 == 2 else 3
                notices.write(f"{i + 1}\t{channel}\t{target}\t{truncate}\n")

    digest = hashlib.sha256(args.out.read_bytes()).hexdigest() if args.instructions <= 1_000_000 else "skipped"
    print(f"wrote {args.out} instructions={args.instructions} sha256={digest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
