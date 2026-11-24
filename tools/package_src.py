#!/usr/bin/env python3
"""把当前源码/文档/经验打成可分发的压缩包。

排除：Mu-Silicium（外部仓库，按 docs 里的说明 clone）、out/ dist/ ota/ ref/ .venv、
     各次构建日志、Payload 里的大二进制（由 sync_payload.py 生成）、__pycache__。

    python3 tools/package_src.py                    # 输出 dist/pista-uefi-src-<日期>.tar.gz
    python3 tools/package_src.py --out /tmp/x.tar.gz
"""
import argparse
import datetime
import hashlib
import os
import subprocess
import tarfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
EXCLUDE_DIRS = {
    "Mu-Silicium", "out", "dist", "ota", "ref", ".venv", "__pycache__",
    ".git", ".idea", ".vscode",
}
EXCLUDE_SUFFIX = {".log", ".pyc", ".img", ".bin", ".lzma", ".fd", ".gz", ".zip", ".tar"}
ALLOW_BIN = {
    # 构建需要的输入（保留）
    "overlay/Platforms/Realme/pistaPkg/FdtBlob/sm8750-realme-pista.dtb",
}
# 关键产物：最好的状态 + 下一步要刷的探针 + 历史基准
KEEP_IMAGES = {
    "dist/test/v2_app_3m.img",
    "dist/test/m58a_probe.img",
    "dist/bisect/m37.img",
}


def should_skip(rel: Path, path: Path) -> bool:
    parts = set(rel.parts)
    if parts & EXCLUDE_DIRS:
        return True
    if path.name.startswith("build_") and path.suffix == ".log":
        return True
    if str(rel) in ALLOW_BIN or str(rel) in KEEP_IMAGES:
        return False
    if path.suffix in EXCLUDE_SUFFIX:
        return True
    return False


def main():
    ap = argparse.ArgumentParser()
    stamp = datetime.datetime.now().strftime("%Y%m%d")
    ap.add_argument("--out", default=str(REPO / "dist" / f"pista-uefi-src-{stamp}.tar.gz"))
    args = ap.parse_args()

    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)

    files = []
    for root, dirs, names in os.walk(REPO):
        root_path = Path(root)
        dirs[:] = [d for d in dirs if d not in EXCLUDE_DIRS]
        for name in names:
            p = root_path / name
            rel = p.relative_to(REPO)
            if should_skip(rel, p):
                continue
            files.append((p, rel))
    # dist/ 整体被排除，这里单独把关键镜像补进来
    seen = {str(rel) for _, rel in files}
    for img in sorted(KEEP_IMAGES):
        p = REPO / img
        if p.is_file() and img not in seen:
            files.append((p, Path(img)))

    files.sort(key=lambda x: str(x[1]))

    with tarfile.open(out, "w:gz") as tar:
        for p, rel in files:
            tar.add(p, arcname=str(Path("pista-uefi-src") / rel))

    digest = hashlib.sha256(out.read_bytes()).hexdigest()
    print(f"+ {out}  {out.stat().st_size} bytes  ({len(files)} files)")
    print(f"  sha256 {digest}")
    kept = [i for i in KEEP_IMAGES if (REPO / i).is_file()]
    if kept:
        print("  附带镜像：")
        for i in kept:
            print(f"    {i}  {(REPO / i).stat().st_size} bytes")
    print("  已排除：Mu-Silicium / out / ota / 构建日志 / Payload 大二进制")


if __name__ == "__main__":
    main()
