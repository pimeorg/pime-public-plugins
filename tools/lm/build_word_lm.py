#!/usr/bin/env python3
"""Build PLM1 (paged binary word-level bigram language model) for pime-pinyin-translate.

Extracts word-to-word transitions (w1 -> w2) from:
  1. Multi-word decomposition of the full dictionary (3..8 char phrases split
     into valid constituent dictionary words, weighted by phrase frequency).
  2. Optional external corpus bigram TSV (--corpus-bigrams: w1<TAB>w2<TAB>count).

Layout (little-endian):
  Header (64 bytes):
    0..4   magic = b"PLM1"
    4..8   version = 1
    8..12  entry_count
    12..16 block_size = 4096
    16..20 block_count
    20..24 index_offset
    24..28 data_offset
    28..64 reserved[9]

  Sparse index: block_count * 8 bytes (uint64 first_hash of each 4 KB block)
  Data blocks:  block_count * 4096 bytes (self-contained):
    uint16 count, uint16 reserved
    repeated count times (10 bytes each, sorted by hash ascending):
      uint64 hash64 (FNV-1a 64-bit of w1 + 0x1F + w2)
      int16  score_q8 (log2 P(w2 | w1) * 256, clamped to [-32768, 0])
"""
from __future__ import annotations

import argparse
import collections
import io
import math
import struct
import sys
from pathlib import Path

BLOCK_SIZE = 4096
HEADER_SIZE = 64
RECORD_SIZE = 10
MAX_PER_BLOCK = (BLOCK_SIZE - 4) // RECORD_SIZE  # 409


def fnv1a_64(w1: str, w2: str) -> int:
    data = w1.encode("utf-8") + b"\x1f" + w2.encode("utf-8")
    h = 14695981039346656037
    for b in data:
        h ^= b
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def quantize_q8(prob: float) -> int:
    if prob <= 0.0:
        return -32768
    q = int(round(math.log2(prob) * 256.0))
    if q > 0:
        return 0
    if q < -32768:
        return -32768
    return q


def build_from_dict(dict_path: Path, corpus_path: Path | None,
                    limit: int) -> list[tuple[int, int]]:
    word_freq: dict[str, int] = {}
    phrases: list[tuple[str, int]] = []
    with io.open(dict_path, encoding="utf-8") as handle:
        for line in handle:
            line = line.rstrip("\r\n")
            if not line or line[0] == "#":
                continue
            parts = line.split("\t")
            if len(parts) < 3:
                continue
            word = parts[1]
            try:
                freq = int(parts[2])
            except ValueError:
                continue
            if freq <= 0:
                continue
            prev = word_freq.get(word, 0)
            if freq > prev:
                word_freq[word] = freq
            n = len(word)
            if 3 <= n <= 8:
                phrases.append((word, freq))

    bigrams: collections.Counter[tuple[str, str]] = collections.Counter()
    left_totals: collections.Counter[str] = collections.Counter()

    # Decompose 3..8 char dictionary phrases into valid constituent word pairs
    # Prefer balanced splits (e.g. 2+2, 2+1, 1+2, 2+3, 3+2) where both parts
    # exist as known words in the dictionary.
    for phrase, freq in phrases:
        n = len(phrase)
        best_splits: list[tuple[float, str, str]] = []
        for split in range(1, n):
            w1 = phrase[:split]
            w2 = phrase[split:]
            f1 = word_freq.get(w1, 0)
            f2 = word_freq.get(w2, 0)
            if f1 > 0 and f2 > 0:
                # Score split by geometric mean of constituent word frequencies
                # with a preference for multi-char constituents over 1-char splits.
                bonus = 4.0 if (len(w1) >= 2 and len(w2) >= 2) else 1.0
                score = bonus * math.sqrt(float(f1) * float(f2))
                best_splits.append((score, w1, w2))
        if not best_splits:
            continue
        best_splits.sort(key=lambda x: -x[0])
        # Take the top split (and second if close) to avoid noisy decompositions
        w = max(1, freq)
        _, a, b = best_splits[0]
        bigrams[(a, b)] += w
        left_totals[a] += w
        if len(best_splits) >= 2 and best_splits[1][0] >= best_splits[0][0] * 0.5:
            _, a2, b2 = best_splits[1]
            w2 = max(1, w // 2)
            bigrams[(a2, b2)] += w2
            left_totals[a2] += w2

    # Also merge optional external real-corpus bigrams (w1<TAB>w2<TAB>count)
    if corpus_path and corpus_path.exists():
        with io.open(corpus_path, encoding="utf-8") as handle:
            for line in handle:
                line = line.rstrip("\r\n")
                if not line or line[0] == "#":
                    continue
                parts = line.split("\t")
                if len(parts) < 3:
                    continue
                w1, w2 = parts[0], parts[1]
                try:
                    c = int(parts[2])
                except ValueError:
                    continue
                if c <= 0:
                    continue
                # Real corpus bigrams get 4x weight so authentic sentence syntax dominates
                bigrams[(w1, w2)] += c * 4
                left_totals[w1] += c * 4

    top = bigrams.most_common(limit)
    # Deduplicate by hash64 (keep higher score if collision ever occurs)
    by_hash: dict[int, int] = {}
    for (w1, w2), count in top:
        denom = left_totals[w1]
        if denom <= 0:
            continue
        q8 = quantize_q8(count / denom)
        h = fnv1a_64(w1, w2)
        if h == 0:
            continue
        prev = by_hash.get(h)
        if prev is None or q8 > prev:
            by_hash[h] = q8

    return sorted(by_hash.items(), key=lambda x: x[0])


def write_plm1(rows: list[tuple[int, int]], out_path: Path) -> tuple[int, int]:
    index_parts: list[bytes] = []
    data_parts: list[bytes] = []

    for i in range(0, len(rows), MAX_PER_BLOCK):
        chunk = rows[i:i + MAX_PER_BLOCK]
        index_parts.append(struct.pack("<Q", chunk[0][0]))
        body = bytearray(struct.pack("<HH", len(chunk), 0))
        for h, q8 in chunk:
            body += struct.pack("<Qh", h, q8)
        body += b"\x00" * (BLOCK_SIZE - len(body))
        data_parts.append(bytes(body))

    def align4k(n: int) -> int:
        return (n + BLOCK_SIZE - 1) & ~(BLOCK_SIZE - 1)

    idx_blob = b"".join(index_parts)
    data_blob = b"".join(data_parts)
    idx_off = HEADER_SIZE
    data_off = align4k(idx_off + len(idx_blob))

    header = struct.pack(
        "<4sIIIIII9I",
        b"PLM1",
        1,
        len(rows),
        BLOCK_SIZE,
        len(index_parts),
        idx_off,
        data_off,
        0, 0, 0, 0, 0, 0, 0, 0, 0,
    )
    assert len(header) == HEADER_SIZE

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with io.open(out_path, "wb") as handle:
        handle.write(header)
        handle.write(idx_blob)
        pad = data_off - (idx_off + len(idx_blob))
        if pad:
            handle.write(b"\x00" * pad)
        handle.write(data_blob)

    return len(rows), data_off + len(data_blob)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dict", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--corpus-bigrams", type=Path, default=None)
    parser.add_argument("--limit", type=int, default=350000)
    args = parser.parse_args()

    rows = build_from_dict(args.dict, args.corpus_bigrams, args.limit)
    count, total_bytes = write_plm1(rows, args.out)
    print(f"build_word_lm: {count:,} word bigrams, {total_bytes:,} bytes -> {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
