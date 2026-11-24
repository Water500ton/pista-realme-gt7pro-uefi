#!/usr/bin/env python3
"""Merge a Qualcomm board DTB with a DTBO overlay and copy the overlay's root
properties (model / msm-id / board-id / oplus,project-id / oplus,hw-id), which
`fdtoverlay` itself does not propagate.

Usage: merge_dtb.py BASE.dtb OVERLAY.dtb OUT.dtb
"""
import shutil
import subprocess
import sys

ROOT_PROPS = [
    ("model", "s"),
    ("qcom,msm-id", "x"),
    ("qcom,board-id", "x"),
    ("oplus,project-id", "x"),
    ("oplus,hw-id", "x"),
]


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout.strip()


def main():
    base, ovl, out = sys.argv[1:4]
    shutil.copy(base, out)
    subprocess.run(["fdtoverlay", "-i", out, "-o", out + ".tmp", ovl], check=True)
    shutil.move(out + ".tmp", out)

    copied = []
    for prop, typ in ROOT_PROPS:
        try:
            val = run("fdtget", "-t", typ, ovl, "/", prop)
        except subprocess.CalledProcessError:
            continue
        cells = val.split() if typ == "x" else [val]
        subprocess.run(["fdtput", "-t", typ, out, "/", prop] + cells, check=True)
        copied.append(f"{prop}={val}")
    print("merged:", out)
    for c in copied:
        print("  root prop", c)


if __name__ == "__main__":
    main()
