#!/usr/bin/env python3
"""Deterministic native-simulator benchmark for pime-pinyin-translate.

Example (from the public-plugin root):
  python tests/perf/pinyin_translate_bench.py \
      --sim build/native/sim/sim_pime_pinyin_translate.exe
  python tests/perf/pinyin_translate_bench.py \
      --sim build/native/sim/sim_pime_pinyin_translate.exe \
      --compare C:/path/to/baseline/sim_pime_pinyin_translate.exe

The benchmark includes simulator startup and dictionary loading once per batch;
use results to compare builds on the same machine, not as WASM device latency.
"""

from __future__ import annotations

import argparse
import hashlib
import random
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import cbor  # noqa: E402

SETTINGS = {
    "max_candidates": 64,
    "fuzzy": True,
    "collocation_weight": 500,
    "english_passthrough": True,
}


def make_frames(seed: int) -> list[dict]:
    rng = random.Random(seed)
    syllables: set[str] = set()
    dictionary = ROOT / "data/pinyin/pinyin.dict"
    for line in dictionary.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            syllables.update(line.split("\t", 1)[0].split())
    syllables = sorted(syllables)
    if not syllables:
        raise RuntimeError(f"no syllables found in {dictionary}")

    frames: list[dict] = []

    def add(text: str, fuzzy: bool) -> None:
        text = text[:64]
        settings = dict(SETTINGS, fuzzy=fuzzy)
        frames.append({
            "event": {"type": "text", "text": text},
            "workspace": {"plugin/pime-pinyin-parse/raw": text},
            "context": {},
            "config": {"settings": settings},
            "assets": {},
        })

    for _ in range(600):
        parts = [rng.choice(syllables) for _ in range(rng.randint(1, 12))]
        mode = rng.randrange(5)
        if mode == 0:
            text = "".join(parts)
        elif mode == 1:
            text = "".join(syllable[0] for syllable in parts)
        elif mode == 2:
            text = "".join(
                syllable if rng.random() < 0.5 else syllable[0]
                for syllable in parts
            )
        elif mode == 3:
            text = "".join(
                syllable[:rng.randint(1, len(syllable))]
                for syllable in parts
            )
        else:
            text = "".join(rng.choice(syllables) for _ in parts)
        add(text, bool(rng.randrange(2)))

    for length in (1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64):
        for _ in range(20):
            add("".join(rng.choice("abcdefghijklmnopqrstuvwxyz")
                        for _ in range(length)), bool(rng.randrange(2)))
    for syllable in syllables:
        add(syllable, bool(rng.randrange(2)))
    return frames


def run(simulator: Path, assets: Path, init_hex: str, payload: bytes,
        frame_count: int) -> tuple[bytes, float]:
    started = time.perf_counter()
    result = subprocess.run(
        [str(simulator), "--assets", str(assets), "--init", init_hex],
        input=payload,
        capture_output=True,
        check=False,
    )
    elapsed = time.perf_counter() - started
    if result.returncode:
        raise RuntimeError(
            f"{simulator} exited {result.returncode}: "
            f"{result.stderr.decode(errors='replace')}"
        )
    decoded = cbor.loads(result.stdout)
    if not isinstance(decoded, list) or len(decoded) != frame_count:
        raise RuntimeError(
            f"{simulator} returned {len(decoded) if isinstance(decoded, list) else 'non-batch'} "
            f"frames; expected {frame_count}"
        )
    return result.stdout, elapsed


def focused_frames(scenario: str, settings: dict) -> list[dict]:
    if scenario == "short":
        readings = [(text, []) for text in (
            "s", "y", "z", "c", "w", "n", "l", "sh", "zh", "ch",
            "shi", "yi", "ni", "xi", "nh", "ws", "hbg", "xian",
        )] * 12
    else:
        readings = [
            ("wishi", ["wushi", "woshi"]),
            ("xxiex", ["xiex"]),
            ("nihap", ["nihao"]),
            ("zhogn", ["zhong"]),
            ("nihhao", ["nihao"]),
            ("xxie", ["xie"]),
            ("xiee", ["xie"]),
            ("i", ["s", "y", "z", "w", "sh", "zh", "ch"]),
            ("nihaox", ["nihao", "nihaoma", "nihaoya"]),
        ] * 16
    return [{
        "event": {"type": "text", "text": text},
        "workspace": {
            "plugin/pime-pinyin-parse/raw": text,
            "plugin/pime-pinyin-parse/corrections": corrections,
        },
        "context": {},
        "config": {"settings": settings},
        "assets": {},
    } for text, corrections in readings]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sim", type=Path, required=True,
                        help="sim_pime_pinyin_translate executable to measure")
    parser.add_argument("--compare", type=Path,
                        help="optional baseline executable for timing and output diff")
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--seed", type=lambda value: int(value, 0), default=0xD1FF)
    parser.add_argument("--scenario", choices=("legacy", "mixed", "short", "corrections"),
                        default="legacy")
    parser.add_argument("--max-candidates", type=int, default=64)
    parser.add_argument("--context-candidates", type=int, default=0)
    parser.add_argument("--fuzzy", choices=("on", "off"), default="on")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be at least 1")

    if not 1 <= args.max_candidates <= 4096:
        parser.error("--max-candidates must be 1..4096")
    if not 0 <= args.context_candidates <= 4096:
        parser.error("--context-candidates must be 0..4096")
    simulator = args.sim.resolve()
    baseline = args.compare.resolve() if args.compare else None
    assets = (ROOT / "plugins/translate/pime-pinyin-translate/assets").resolve()
    settings = dict(SETTINGS, max_candidates=args.max_candidates,
                    fuzzy=args.fuzzy == "on")
    frames = (make_frames(args.seed) if args.scenario in ("legacy", "mixed")
              else focused_frames(args.scenario, settings))
    # Plugin settings are init-only. Legacy retains the original payload/hash;
    # mixed explicitly tests one real fuzzy mode per simulator process.
    if args.scenario != "legacy":
        for frame in frames:
            frame["config"]["settings"] = settings
    if args.context_candidates:
        for frame in frames:
            frame["context"]["max_candidates"] = args.context_candidates
    payload = cbor.dumps(frames)
    init = cbor.dumps({
        "settings": settings,
        "assets": {},
        "abi": {"major": 1, "minor": 0},
    }).hex()

    timings: dict[str, list[float]] = {"current": []}
    if baseline:
        timings["baseline"] = []
    outputs: dict[str, bytes] = {}
    for round_index in range(args.rounds):
        jobs = [("baseline", baseline), ("current", simulator)] if baseline else [
            ("current", simulator)
        ]
        if round_index % 2:
            jobs.reverse()
        for label, executable in jobs:
            assert executable is not None
            output, elapsed = run(executable, assets, init, payload, len(frames))
            timings[label].append(elapsed)
            outputs[label] = output
            other = "baseline" if label == "current" else "current"
            if other in outputs and outputs[other] != output:
                print(f"outputs_identical=false round={round_index + 1}")
                return 1

    print(f"scenario={args.scenario} max_candidates={args.max_candidates} "
          f"context_candidates={args.context_candidates} fuzzy={args.fuzzy}")
    print(f"frames={len(frames)} input_bytes={len(payload)} seed=0x{args.seed:X}")
    print(f"output_sha256={hashlib.sha256(outputs['current']).hexdigest()}")
    for label, values in timings.items():
        median = statistics.median(values)
        print(
            f"{label}: median={median:.3f}s "
            f"{median * 1000 / len(frames):.3f}ms/frame "
            f"rounds={[round(value, 3) for value in values]}"
        )
    if baseline:
        identical = outputs["baseline"] == outputs["current"]
        print(f"outputs_identical={str(identical).lower()}")
        if not identical:
            return 1
        speedup = (
            statistics.median(timings["baseline"])
            / statistics.median(timings["current"])
        )
        print(f"speedup={speedup:.2f}x")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
