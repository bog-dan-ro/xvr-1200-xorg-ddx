#!/usr/bin/env python3
"""Normalize Phase-3 raw release measurements and compute seven-run stats."""

from __future__ import annotations

import argparse
import csv
import math
import pathlib
import re
import statistics
from collections import defaultdict


COLUMNS = [
    "suite",
    "path",
    "control",
    "operation",
    "pattern",
    "size_class",
    "width",
    "height",
    "bytes",
    "count",
    "sample",
    "iterations",
    "ns_per_op",
    "throughput_unit",
    "throughput",
    "submitted_pixels",
    "bbox_pixels",
    "bbox_inflation",
    "failures",
    "source",
]


def blank_row() -> dict[str, object]:
    return {column: "" for column in COLUMNS}


def read_tsv(path: pathlib.Path) -> list[dict[str, str]]:
    with path.open(newline="") as stream:
        return list(csv.DictReader(stream, delimiter="\t"))


def memory_rows(raw: pathlib.Path, name: str) -> list[dict[str, object]]:
    path = raw / name
    if not path.exists():
        return []
    output = []
    for source in read_tsv(path):
        row = blank_row()
        row.update(
            suite="memory",
            path=source["path"],
            control=source["path"],
            operation=source["operation"],
            bytes=source["bytes"],
            sample=source["sample"],
            iterations=source["iterations"],
            ns_per_op=source["ns_per_op"],
            throughput_unit="GiB/s",
            throughput=source["gib_per_s"],
            failures=source["failures"],
            source=name,
        )
        output.append(row)
    return output


def scanout_rows(raw: pathlib.Path) -> list[dict[str, object]]:
    name = "scanout.tsv"
    path = raw / name
    if not path.exists():
        return []
    output = []
    for source in read_tsv(path):
        row = blank_row()
        row.update(
            suite="scanout",
            path=source["path"],
            control="wildcat-kms",
            operation=source["operation"],
            pattern=source["pattern"],
            width=source["width"],
            height=source["height"],
            count=source["count"],
            sample=source["sample"],
            iterations=source["iterations"],
            ns_per_op=source["ns_per_op"],
            throughput_unit="Mpixel/s",
            throughput=source["mpixels_per_s"],
            submitted_pixels=source["submitted_pixels"],
            bbox_pixels=source["bbox_pixels"],
            bbox_inflation=source["bbox_inflation"],
            failures=source["failures"],
            source=name,
        )
        output.append(row)
    return output


def pixman_rows(raw: pathlib.Path) -> list[dict[str, object]]:
    name = "pixman.tsv"
    path = raw / name
    if not path.exists():
        return []
    output = []
    for source in read_tsv(path):
        row = blank_row()
        row.update(
            suite="pixman",
            path=source["path"],
            control="pixman-0.46.4-fast",
            operation=source["operation"],
            size_class=source["size_class"],
            width=source["width"],
            height=source["height"],
            sample=source["sample"],
            iterations=source["iterations"],
            ns_per_op=source["ns_per_op"],
            throughput_unit="Mpixel/s",
            throughput=source["mpixels_per_s"],
            failures=source["failures"],
            source=name,
        )
        output.append(row)
    return output


def bar_rows(raw: pathlib.Path) -> list[dict[str, object]]:
    name = "bar.tsv"
    path = raw / name
    if not path.exists():
        return []
    output = []
    for source in read_tsv(path):
        row = blank_row()
        row.update(
            suite="pci-bar",
            path=source["path"],
            control="diagnostic-only",
            operation=source["operation"],
            bytes=source["bytes"],
            sample=source["sample"],
            iterations=source["iterations"],
            ns_per_op=source["ns_per_op"],
            throughput_unit="GiB/s",
            throughput=source["gib_per_s"],
            failures=source["failures"],
            source=name,
        )
        output.append(row)
    return output


X11PERF = re.compile(
    r"^\s*(?P<reps>\d+)\s+reps\s+@\s+"
    r"(?P<msec>[0-9.]+)\s+msec\s+"
    r"\(\s*(?P<rate>[0-9.]+)/sec\):\s+(?P<operation>.*?)\s*$"
)


def x11perf_rows(raw: pathlib.Path) -> list[dict[str, object]]:
    root = raw / "x11perf"
    if not root.exists():
        return []
    output = []
    for directory in sorted(path for path in root.iterdir() if path.is_dir()):
        control = directory.name
        samples: defaultdict[str, int] = defaultdict(int)
        paths = [directory / "x11perf.raw.txt"]
        paths.extend(sorted(directory.glob("x11perf.resume-*.txt")))
        for path in paths:
            if not path.exists():
                continue
            for line in path.read_text(errors="replace").splitlines():
                match = X11PERF.match(line)
                if not match:
                    continue
                operation = match.group("operation")
                row = blank_row()
                row.update(
                    suite="x11perf",
                    path=control,
                    control=control,
                    operation=operation,
                    sample=samples[operation],
                    iterations=match.group("reps"),
                    ns_per_op=float(match.group("msec")) * 1_000_000,
                    throughput_unit="operations/s",
                    throughput=match.group("rate"),
                    failures=0,
                    source=str(path.relative_to(raw)),
                )
                samples[operation] += 1
                output.append(row)
    return output


def percentile(values: list[float], fraction: float) -> float:
    ordered = sorted(values)
    if len(ordered) == 1:
        return ordered[0]
    position = (len(ordered) - 1) * fraction
    low = math.floor(position)
    high = math.ceil(position)
    if low == high:
        return ordered[low]
    return ordered[low] + (ordered[high] - ordered[low]) * (position - low)


def write_samples(path: pathlib.Path, rows: list[dict[str, object]]) -> None:
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=COLUMNS, delimiter="\t")
        writer.writeheader()
        writer.writerows(rows)


def write_summary(path: pathlib.Path, rows: list[dict[str, object]]) -> None:
    keys = [
        "suite",
        "control",
        "operation",
        "pattern",
        "size_class",
        "width",
        "height",
        "bytes",
        "count",
        "throughput_unit",
    ]
    groups: defaultdict[tuple[object, ...], list[dict[str, object]]] = defaultdict(list)
    for row in rows:
        groups[tuple(row[key] for key in keys)].append(row)
    columns = keys + [
        "samples",
        "median",
        "p10",
        "p90",
        "median_ns_per_op",
        "failures",
    ]
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns, delimiter="\t")
        writer.writeheader()
        for key, group in sorted(groups.items(), key=lambda item: tuple(map(str, item[0]))):
            throughputs = [float(row["throughput"]) for row in group]
            times = [float(row["ns_per_op"]) for row in group]
            result = dict(zip(keys, key, strict=True))
            result.update(
                samples=len(group),
                median=f"{statistics.median(throughputs):.9f}",
                p10=f"{percentile(throughputs, 0.10):.9f}",
                p90=f"{percentile(throughputs, 0.90):.9f}",
                median_ns_per_op=f"{statistics.median(times):.3f}",
                failures=sum(int(row["failures"]) for row in group),
            )
            writer.writerow(result)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("raw_dir", type=pathlib.Path)
    parser.add_argument("--samples", type=pathlib.Path, required=True)
    parser.add_argument("--summary", type=pathlib.Path, required=True)
    args = parser.parse_args()
    rows = []
    rows.extend(memory_rows(args.raw_dir, "mem_dumb.tsv"))
    rows.extend(memory_rows(args.raw_dir, "mem_fbdev.tsv"))
    rows.extend(scanout_rows(args.raw_dir))
    rows.extend(pixman_rows(args.raw_dir))
    rows.extend(bar_rows(args.raw_dir))
    rows.extend(x11perf_rows(args.raw_dir))
    write_samples(args.samples, rows)
    write_summary(args.summary, rows)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
