#!/usr/bin/env python3
"""Summarize x11trace request traffic without hard-coded extension majors."""

from __future__ import annotations

import argparse
import csv
import json
import re
import sys
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import TextIO


FAMILY_ORDER = (
    "PutImage",
    "MIT-SHM ShmPutImage",
    "PolyFillRectangle",
    "CopyArea",
    "Render Composite",
    "Render CompositeGlyphs8/16/32",
    "Other core drawing",
    "Protocol/control/event traffic",
)

CORE_OTHER_DRAWING = {61, 63, 64, 65, 66, 67, 68, 69, 71, 73, 74, 75, 76}
MITSHM_MINORS = {
    0: "QueryVersion",
    1: "ShmAttach",
    2: "ShmDetach",
    3: "ShmPutImage",
    4: "ShmGetImage",
    5: "ShmCreatePixmap",
    6: "ShmAttachFd",
    7: "ShmCreateSegment",
}

PACKET_RE = re.compile(
    r"^\s*(?:(?P<timestamp>\d+(?:\.\d+)?)\s+)?"
    r"(?P<connection>[0-9a-fA-F]{3}):(?P<direction>[<>]):"
    r"(?P<sequence>[0-9a-fA-F]{4}):\s*(?P<bytes>\d+):\s*(?P<body>.*)$"
)
QUERY_RE = re.compile(r"\bRequest\(98\): QueryExtension name='([^']+)'", re.I)
QUERY_REPLY_RE = re.compile(
    r"Reply to QueryExtension: present=(?:true|1).*?major-opcode=(\d+)", re.I
)
EXT_REQUEST_RE = re.compile(r"\b[^ ]+-Request\((\d+),(\d+)\):")
CORE_REQUEST_RE = re.compile(r"(?:^|\s)Request\((\d+)\):")
INT_FIELD_TEMPLATE = r"(?:^|\s){name}=(-?(?:0x[0-9a-fA-F]+|\d+))\b"


@dataclass
class FamilyStats:
    count: int = 0
    request_bytes: int = 0
    rect_count: int = 0
    pixel_bytes: int = 0

    def add(self, request_bytes: int, rect_count: int = 0,
            pixel_bytes: int = 0) -> None:
        self.count += 1
        self.request_bytes += request_bytes
        self.rect_count += rect_count
        self.pixel_bytes += pixel_bytes


def int_field(body: str, name: str) -> int | None:
    match = re.search(INT_FIELD_TEMPLATE.format(name=re.escape(name)), body)
    return int(match.group(1), 0) if match else None


def bits_per_pixel(depth: int | None) -> int | None:
    if depth == 1:
        return 1
    if depth in (4, 8):
        return 8
    if depth in (15, 16):
        return 16
    if depth in (24, 30, 32):
        return 32
    return None


def shm_pixel_bytes(body: str) -> int:
    width = int_field(body, "src-width")
    height = int_field(body, "src-height")
    depth = int_field(body, "depth")
    bpp = bits_per_pixel(depth)
    if width is None or height is None or bpp is None:
        return 0
    return ((width * bpp + 7) // 8) * height


def render_minor_family(minor: int, body: str) -> str | None:
    if minor == 8 or re.search(r":\s*Composite\b", body):
        return "Render Composite"
    if minor in (23, 24, 25) or "CompositeGlyphs" in body:
        return "Render CompositeGlyphs8/16/32"
    return None


def parse_trace(stream: TextIO, source: str = "<stream>") -> dict:
    families = {name: FamilyStats() for name in FAMILY_ORDER}
    pending_queries: dict[tuple[str, str], str] = {}
    extensions: dict[str, dict[str, int]] = {}
    extension_by_major: dict[str, dict[int, str]] = {}
    mitshm = {name: 0 for name in MITSHM_MINORS.values()}
    mitshm["CompletionEvents"] = 0
    total_count = 0
    total_bytes = 0
    unparsed_request_lines: list[int] = []

    for line_number, line in enumerate(stream, 1):
        match = PACKET_RE.match(line)
        if not match:
            if ":<:" in line and "Request(" in line:
                unparsed_request_lines.append(line_number)
            continue

        connection = match.group("connection").lower()
        direction = match.group("direction")
        sequence = match.group("sequence").lower()
        body = match.group("body")

        if direction == ">":
            reply = QUERY_REPLY_RE.search(body)
            query_name = pending_queries.pop((connection, sequence), None)
            if reply and query_name:
                major = int(reply.group(1))
                extensions.setdefault(connection, {})[query_name] = major
                extension_by_major.setdefault(connection, {})[major] = query_name
            if ("MIT-SHM" in body and "Completion" in body) or (
                    "Completion" in body and
                    extensions.get(connection, {}).get("MIT-SHM") is not None):
                mitshm["CompletionEvents"] += 1
            continue

        request_bytes = int(match.group("bytes"))
        total_count += 1
        total_bytes += request_bytes

        query = QUERY_RE.search(body)
        if query:
            pending_queries[(connection, sequence)] = query.group(1)

        core_match = CORE_REQUEST_RE.search(body)
        ext_match = EXT_REQUEST_RE.search(body)
        core_opcode = int(core_match.group(1)) if core_match else None
        ext_major = int(ext_match.group(1)) if ext_match else None
        ext_minor = int(ext_match.group(2)) if ext_match else None
        ext_name = (extension_by_major.get(connection, {}).get(ext_major)
                    if ext_major is not None else None)

        family = "Protocol/control/event traffic"
        rects = 0
        pixels = 0

        if core_opcode == 72:
            family = "PutImage"
            rects = 1
            pixels = max(0, request_bytes - 24)
        elif core_opcode == 70:
            family = "PolyFillRectangle"
            rects = max(0, (request_bytes - 12) // 8)
        elif core_opcode == 62:
            family = "CopyArea"
            rects = 1
        elif core_opcode in CORE_OTHER_DRAWING:
            family = "Other core drawing"
        elif ext_name == "MIT-SHM" and ext_minor is not None:
            minor_name = MITSHM_MINORS.get(ext_minor)
            if minor_name:
                mitshm[minor_name] += 1
            if ext_minor == 3:
                family = "MIT-SHM ShmPutImage"
                rects = 1
                pixels = shm_pixel_bytes(body)
        elif ext_name == "RENDER" and ext_minor is not None:
            family = render_minor_family(ext_minor, body) or family
            if family == "Render Composite":
                rects = 1

        families[family].add(request_bytes, rects, pixels)

    result = {
        "source": source,
        "total_request_count": total_count,
        "total_request_bytes": total_bytes,
        "families": {},
        "extensions": extensions,
        "mitshm": mitshm,
        "unparsed_request_lines": unparsed_request_lines,
    }
    for name in FAMILY_ORDER:
        values = asdict(families[name])
        values["percent_request_bytes"] = (
            100.0 * values["request_bytes"] / total_bytes if total_bytes else 0.0
        )
        result["families"][name] = values
    return result


def write_tsv(result: dict, stream: TextIO) -> None:
    writer = csv.writer(stream, delimiter="\t", lineterminator="\n")
    writer.writerow(("trace", "family", "count", "request_bytes",
                     "percent_request_bytes", "rect_count", "pixel_bytes"))
    for name in FAMILY_ORDER:
        stats = result["families"][name]
        writer.writerow((result["source"], name, stats["count"],
                         stats["request_bytes"],
                         f"{stats['percent_request_bytes']:.6f}",
                         stats["rect_count"], stats["pixel_bytes"]))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("trace", type=Path, help="raw x11trace output")
    parser.add_argument("--json", type=Path, help="write JSON summary")
    parser.add_argument("--tsv", type=Path, help="write TSV family table")
    args = parser.parse_args()

    with args.trace.open("r", encoding="utf-8", errors="replace") as stream:
        result = parse_trace(stream, str(args.trace))

    if args.json:
        args.json.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n",
                             encoding="utf-8")
    if args.tsv:
        with args.tsv.open("w", encoding="utf-8", newline="") as stream:
            write_tsv(result, stream)
    if not args.json and not args.tsv:
        json.dump(result, sys.stdout, indent=2, sort_keys=True)
        sys.stdout.write("\n")
    return 1 if result["unparsed_request_lines"] else 0


if __name__ == "__main__":
    raise SystemExit(main())

