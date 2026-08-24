#!/usr/bin/env python3
"""Compare the DDX's public 2D subset with the canonical kernel UAPI."""

import pathlib
import re
import sys


def struct_fields(text: str, name: str) -> list[tuple[str, str]]:
    match = re.search(
        rf"struct\s+{re.escape(name)}\s*\{{(?P<body>.*?)\}}\s*;",
        text,
        re.S,
    )
    if not match:
        raise AssertionError(f"missing struct {name}")
    return re.findall(r"\b(__u(?:32|64))\s+(\w+)\s*;", match.group("body"))


def numeric_define(text: str, name: str) -> int:
    match = re.search(
        rf"^\s*#define\s+{re.escape(name)}\s+([^/\s]+)",
        text,
        re.M,
    )
    if not match:
        raise AssertionError(f"missing define {name}")
    return int(match.group(1).rstrip("uUlL"), 0)


def main() -> int:
    if len(sys.argv) != 3:
        raise SystemExit("usage: test_uapi_sync.py userspace.h kernel.h")
    userspace = pathlib.Path(sys.argv[1]).read_text()
    kernel = pathlib.Path(sys.argv[2]).read_text()
    for name in ("drm_wildcat_2d", "drm_wildcat_2d_upload"):
        if struct_fields(userspace, name) != struct_fields(kernel, name):
            raise AssertionError(
                f"{name} differs:\nuserspace={struct_fields(userspace, name)}"
                f"\nkernel={struct_fields(kernel, name)}"
            )
    for define in (
        "DRM_WILDCAT_2D_FILL",
        "DRM_WILDCAT_2D_COPY",
        "DRM_WILDCAT_2D",
        "DRM_WILDCAT_2D_UPLOAD",
    ):
        if numeric_define(userspace, define) != numeric_define(kernel, define):
            raise AssertionError(f"{define} differs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
