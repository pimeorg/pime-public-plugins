#!/usr/bin/env python3
"""Build a PDICT v1 (PDI1) paged binary dictionary for pime-pinyin-translate.

Layout (little-endian):
  Header (64 bytes):
    0..4   magic = b"PDI1"
    4..8   version = 1
    8..12  flags (bit 0 = delta/patch dict; freq < 0 suppresses entry)
    12..16 entry_count (primary)
    16..20 block_size = 4096
    20..24 primary_block_count
    24..28 primary_index_offset
    28..32 primary_data_offset
    32..36 init_entry_count
    36..40 init_block_count
    40..44 init_index_offset
    44..48 init_data_offset
    48..52 weight_bias (int32)
    52..64 reserved[3]

  Primary index: primary_block_count * 64 bytes:
    uint8  key_len
    char   first_key[63]

  Primary data: primary_block_count * 4096 bytes (self-contained blocks):
    uint16 count, uint16 reserved
    repeated count times:
      uint8 key_len, uint8 text_len, int32 freq, char key[key_len], char text[text_len]

  Initials index: init_block_count * 16 bytes:
    uint8  init_len
    char   first_init[15]

  Initials data: init_block_count * 4096 bytes (self-contained blocks):
    uint16 count, uint16 reserved
    repeated count times:
      uint8 init_len, uint8 key_len, uint8 text_len, uint8 pad, int32 freq,
      char init[init_len], char key[key_len], char text[text_len]
"""
from __future__ import annotations

import argparse
import collections
import io
import struct
import sys
from pathlib import Path

BLOCK_SIZE = 4096
HEADER_SIZE = 64
PRIM_IDX_REC = 64
INIT_IDX_REC = 16


def initials_of(key: str) -> str:
    parts = key.split(" ")
    if len(parts) < 2 or len(parts) > 8:
        return ""
    out = []
    for p in parts:
        if not p:
            return ""
        out.append(p[0])
    return "".join(out)


def pack_primary_blocks(entries: list[tuple[bytes, bytes, int]]) -> tuple[bytes, bytes, int]:
    """Pack sorted (key_b, text_b, freq) into 4 KB blocks + sparse index."""
    if not entries:
        return b"", b"", 0
    index_parts: list[bytes] = []
    data_parts: list[bytes] = []

    cur_recs: list[bytes] = []
    cur_size = 4
    first_key = b""

    def flush():
        nonlocal cur_recs, cur_size, first_key
        if not cur_recs:
            return
        fk = first_key[:63]
        index_parts.append(struct.pack("<B", len(fk)) + fk + b"\x00" * (63 - len(fk)))
        body = struct.pack("<HH", len(cur_recs), 0) + b"".join(cur_recs)
        pad = BLOCK_SIZE - len(body)
        data_parts.append(body + b"\x00" * pad)
        cur_recs = []
        cur_size = 4
        first_key = b""

    for key_b, text_b, freq in entries:
        if len(key_b) == 0 or len(key_b) > 63 or len(text_b) == 0 or len(text_b) > 95:
            continue
        rec = struct.pack("<BBi", len(key_b), len(text_b), freq) + key_b + text_b
        if cur_size + len(rec) > BLOCK_SIZE or len(cur_recs) >= 65535:
            flush()
        if not cur_recs:
            first_key = key_b
        cur_recs.append(rec)
        cur_size += len(rec)
    flush()

    return b"".join(index_parts), b"".join(data_parts), len(index_parts)


def pack_initials_blocks(entries: list[tuple[bytes, bytes, bytes, int]]) -> tuple[bytes, bytes, int]:
    """Pack sorted (init_b, key_b, text_b, freq) into 4 KB blocks + sparse index."""
    if not entries:
        return b"", b"", 0
    index_parts: list[bytes] = []
    data_parts: list[bytes] = []

    cur_recs: list[bytes] = []
    cur_size = 4
    first_init = b""

    def flush():
        nonlocal cur_recs, cur_size, first_init
        if not cur_recs:
            return
        fi = first_init[:15]
        index_parts.append(struct.pack("<B", len(fi)) + fi + b"\x00" * (15 - len(fi)))
        body = struct.pack("<HH", len(cur_recs), 0) + b"".join(cur_recs)
        pad = BLOCK_SIZE - len(body)
        data_parts.append(body + b"\x00" * pad)
        cur_recs = []
        cur_size = 4
        first_init = b""

    for init_b, key_b, text_b, freq in entries:
        if (len(init_b) < 2 or len(init_b) > 15 or len(key_b) == 0 or
                len(key_b) > 63 or len(text_b) == 0 or len(text_b) > 95):
            continue
        rec = struct.pack("<BBBBi", len(init_b), len(key_b), len(text_b), 0, freq) + init_b + key_b + text_b
        if cur_size + len(rec) > BLOCK_SIZE or len(cur_recs) >= 65535:
            flush()
        if not cur_recs:
            first_init = init_b
        cur_recs.append(rec)
        cur_size += len(rec)
    flush()

    return b"".join(index_parts), b"".join(data_parts), len(index_parts)


def read_tsv(path: Path, allow_negative: bool) -> list[tuple[str, str, int]]:
    merged: dict[tuple[str, str], int] = {}
    with io.open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.rstrip("\r\n")
            if not line or line[0] == "#":
                continue
            parts = line.split("\t")
            if len(parts) < 2:
                continue
            key = parts[0].strip()
            text = parts[1].strip()
            if not key or not text:
                continue
            freq = 100
            if len(parts) >= 3:
                try:
                    freq = int(parts[2].strip())
                except ValueError:
                    continue
            if freq < 0 and not allow_negative:
                continue
            slot = (key, text)
            prev = merged.get(slot)
            if prev is None or freq > prev or (allow_negative and freq < 0):
                merged[slot] = freq
    return [(k, t, f) for (k, t), f in merged.items()]


def build_pdict(raw_entries: list[tuple[str, str, int]], out_path: Path,
                init_topk: int = 32, flags: int = 0, weight_bias: int = 0,
                build_initials: bool = True) -> tuple[int, int, int]:
    # Sort primary by (key bytes, -freq, text bytes)
    primary_sorted = sorted(
        [(k.encode("utf-8"), t.encode("utf-8"), f) for k, t, f in raw_entries],
        key=lambda x: (x[0], -x[2], x[1]),
    )
    prim_idx, prim_data, prim_blocks = pack_primary_blocks(primary_sorted)

    init_entries: list[tuple[bytes, bytes, bytes, int]] = []
    if build_initials:
        buckets: dict[str, list[tuple[int, str, str]]] = collections.defaultdict(list)
        for k, t, f in raw_entries:
            if f <= 0:
                continue
            ini = initials_of(k)
            if not ini:
                continue
            buckets[ini].append((f, k, t))
        for ini in sorted(buckets.keys()):
            items = buckets[ini]
            items.sort(key=lambda x: (-x[0], x[1], x[2]))
            limit = min(len(items), init_topk)
            ini_b = ini.encode("ascii")
            for f, k, t in items[:limit]:
                init_entries.append((ini_b, k.encode("utf-8"), t.encode("utf-8"), f))
    init_idx, init_data, init_blocks = pack_initials_blocks(init_entries)

    def align4k(n: int) -> int:
        return (n + BLOCK_SIZE - 1) & ~(BLOCK_SIZE - 1)

    prim_idx_off = HEADER_SIZE
    prim_data_off = align4k(prim_idx_off + len(prim_idx))
    init_idx_off = prim_data_off + len(prim_data)
    init_data_off = align4k(init_idx_off + len(init_idx))

    header = struct.pack(
        "<4sIIIIIIIIIIIi3I",
        b"PDI1",
        1,
        flags,
        len(primary_sorted),
        BLOCK_SIZE,
        prim_blocks,
        prim_idx_off,
        prim_data_off,
        len(init_entries),
        init_blocks,
        init_idx_off,
        init_data_off,
        weight_bias,
        0, 0, 0,
    )
    assert len(header) == HEADER_SIZE

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with io.open(out_path, "wb") as handle:
        handle.write(header)
        handle.write(prim_idx)
        pad1 = prim_data_off - (prim_idx_off + len(prim_idx))
        if pad1:
            handle.write(b"\x00" * pad1)
        handle.write(prim_data)
        handle.write(init_idx)
        pad2 = init_data_off - (init_idx_off + len(init_idx))
        if pad2:
            handle.write(b"\x00" * pad2)
        handle.write(init_data)

    total_bytes = init_data_off + len(init_data)
    return len(primary_sorted), len(init_entries), total_bytes


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--in", dest="inp", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--init-topk", type=int, default=32)
    parser.add_argument("--no-initials", action="store_true")
    parser.add_argument("--delta", action="store_true")
    parser.add_argument("--bias", type=int, default=0)
    args = parser.parse_args()

    entries = read_tsv(args.inp, allow_negative=args.delta)
    n_prim, n_init, n_bytes = build_pdict(
        entries,
        args.out,
        init_topk=args.init_topk,
        flags=1 if args.delta else 0,
        weight_bias=args.bias,
        build_initials=not args.no_initials,
    )
    print(
        f"pdict_build: {n_prim} primary, {n_init} initials, "
        f"{n_bytes:,} bytes -> {args.out}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
