#!/usr/bin/env python3
"""Build the predict-context asset tables from the pinyin dictionary.

    python tools/predict_assets/build.py data/pinyin/pinyin.dict OUTDIR

Writes three tables next to each other:

    continuation.tsv  <prefix>\t<next>\t<weight>
    collocations.tsv  <c1><c2>\t<weight>
    trigrams.tsv      <c1><c2><c3>\t<weight>

`continuation` splits every multi-word dictionary entry into two halves that
are themselves dictionary words ("今天天气" -> 今天 + 天气), so the table
holds real word-level continuations instead of a hand-written list.

`collocations` counts adjacent character pairs weighted by word frequency.
`trigrams` does the same for character triples, keeping only the strongest
followers so the table stays small.

The output is capped by size: the plugin loads each file into a fixed buffer,
so the generator prints the byte size and the caller checks it against the
manifest budget.
"""
from __future__ import annotations

import argparse
import collections
import sys
from pathlib import Path


def read_dict(path: Path) -> dict[str, int]:
    words: dict[str, int] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line or line.startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 3:
            continue
        try:
            freq = int(cols[2])
        except ValueError:
            continue
        text = cols[1]
        if freq > words.get(text, 0):
            words[text] = freq
    return words


def continuation(words: dict[str, int], limit: int) -> list[tuple[str, str, int]]:
    """Split dictionary words into two dictionary halves."""
    best: dict[tuple[str, str], int] = {}
    for word, freq in words.items():
        chars = list(word)
        if len(chars) < 3 or len(chars) > 6:
            continue
        for cut in range(2, len(chars)):
            left, right = "".join(chars[:cut]), "".join(chars[cut:])
            if left in words and right in words:
                key = (left, right)
                if freq > best.get(key, 0):
                    best[key] = freq
    ordered = sorted(best.items(), key=lambda kv: (-kv[1], kv[0]))
    return [(left, right, freq) for (left, right), freq in ordered[:limit]]


def collocations(words: dict[str, int], per_char: int) -> list[tuple[str, str, int]]:
    pairs: collections.Counter[tuple[str, str]] = collections.Counter()
    for word, freq in words.items():
        chars = list(word)
        for left, right in zip(chars, chars[1:]):
            pairs[(left, right)] += freq
    per_left: dict[str, list[tuple[int, str]]] = collections.defaultdict(list)
    for (left, right), weight in pairs.items():
        per_left[left].append((weight, right))
    kept: list[tuple[str, str, int]] = []
    for left, followers in per_left.items():
        followers.sort(reverse=True)
        for weight, right in followers[:per_char]:
            kept.append((left, right, weight))
    kept.sort(key=lambda row: (row[0], -row[2]))
    return kept


def trigrams(words: dict[str, int], per_pair: int,
             min_weight: int) -> list[tuple[str, str, str, int]]:
    triples: collections.Counter[tuple[str, str, str]] = collections.Counter()
    for word, freq in words.items():
        chars = list(word)
        for i in range(len(chars) - 2):
            triples[(chars[i], chars[i + 1], chars[i + 2])] += freq
    per_prefix: dict[tuple[str, str], list[tuple[int, str]]] = collections.defaultdict(list)
    for (a, b, c), weight in triples.items():
        per_prefix[(a, b)].append((weight, c))
    kept: list[tuple[str, str, str, int]] = []
    for (a, b), followers in per_prefix.items():
        followers.sort(reverse=True)
        taken = 0
        for weight, c in followers:
            if taken >= per_pair or weight < min_weight:
                break
            kept.append((a, b, c, weight))
            taken += 1
    kept.sort(key=lambda row: (row[0], row[1], -row[3]))
    return kept


def write_table(path: Path, header: list[str], rows: list[str]) -> int:
    text = "\n".join(header + rows) + "\n"
    path.write_text(text, encoding="utf-8")
    return len(text.encode("utf-8"))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("dict", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--continuation-limit", type=int, default=3000)
    parser.add_argument("--collocation-per-char", type=int, default=4)
    parser.add_argument("--trigram-per-pair", type=int, default=2)
    parser.add_argument("--trigram-min-weight", type=int, default=10000)
    args = parser.parse_args()

    words = read_dict(args.dict)
    if not words:
        sys.exit(f"predict_assets: no entries in {args.dict}")
    args.out.mkdir(parents=True, exist_ok=True)

    cont = continuation(words, args.continuation_limit)
    coll = collocations(words, args.collocation_per_char)
    tri = trigrams(words, args.trigram_per_pair, args.trigram_min_weight)

    sizes = {
        "continuation.tsv": write_table(
            args.out / "continuation.tsv",
            ["# 接续表：<前文后缀>\\t<下一词>\\t<权重>，由词表按词切分生成。"],
            [f"{a}\t{b}\t{w}" for a, b, w in cont]),
        "collocations.tsv": write_table(
            args.out / "collocations.tsv",
            ["# 字符搭配：<前字><后字>\\t<权重>。"],
            [f"{a}{b}\t{w}" for a, b, w in coll]),
        "trigrams.tsv": write_table(
            args.out / "trigrams.tsv",
            ["# 三字搭配：<前两字><后字>\\t<权重>。"],
            [f"{a}{b}{c}\t{w}" for a, b, c, w in tri]),
    }
    for name, size in sizes.items():
        print(f"{name}: {size} bytes")
    print(f"total: {sum(sizes.values())} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
