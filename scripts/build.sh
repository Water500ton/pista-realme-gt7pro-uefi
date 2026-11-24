#!/usr/bin/env bash
# 克隆 Mu-Silicium、应用驱动补丁、叠加 pista overlay、编译标准 3 MB UEFI 镜像。
# 用法: ./scripts/build.sh [RELEASE|DEBUG]
set -euo pipefail

MODE=${1:-RELEASE}
HERE=$(cd "$(dirname "$0")/.." && pwd)
MU=${MU_SRC:-"$HERE/Mu-Silicium"}

echo "[*] 检查/生成 Silicium 驱动补丁 (*.patched.efi)"
python3 "$HERE/tools/patch_drivers.py"

echo "[*] overlay 静态检查"
python3 "$HERE/tools/verify_overlay.py"

if [ ! -d "$MU/.git" ]; then
  echo "[*] 克隆 Mu-Silicium（含子模块，约 5 GB）"
  git clone --recursive --depth 1 https://github.com/Project-Silicium/Mu-Silicium.git "$MU"
else
  echo "[*] 复用已有仓库: $MU"
fi

echo "[*] 叠加 overlay"
rsync -a "$HERE/overlay/" "$MU/"

echo "[*] Python 构建依赖"
if [ ! -x "$MU/.venv/bin/python" ]; then
  python3 -m venv "$MU/.venv"
fi
"$MU/.venv/bin/pip" install -q -r "$MU/pip-requirements.txt"

# AARCH64 构建不需要 nasm；无 mono 的机器上 NuGet 依赖必然失败，这里直接跳过。
if ! command -v mono >/dev/null 2>&1; then
  echo "[*] 未安装 mono：禁用 mu_nasm 的 NuGet 依赖（AARCH64 不需要）"
  DEP="$MU/Mu_Basecore/BaseTools/Bin/nasm_ext_dep.yaml"
  [ -f "$DEP" ] && mv "$DEP" "$DEP.disabled"
  mkdir -p "$HERE/tools/shims"
  printf '#!/bin/sh\nexit 0\n' > "$HERE/tools/shims/nasm"
  chmod +x "$HERE/tools/shims/nasm"
  export PATH="$HERE/tools/shims:$PATH"
fi

echo "[*] 编译 pista ($MODE)"
( cd "$MU" && .venv/bin/python build_uefi.py -d pista -r "$MODE" )

mkdir -p "$HERE/dist"
cp -f "$MU"/Mu-pista.img "$HERE/dist/"
cp -f "$MU/Build/pistaPkg/${MODE}_CLANGPDB/FV/SILICIUM_UEFI.fd"* "$HERE/dist/" 2>/dev/null || true

echo
echo "[+] 产物:"
ls -lh "$HERE/dist/Mu-pista.img" "$HERE/dist/SILICIUM_UEFI.fd" 2>/dev/null || true
echo
echo "[*] 产物结构校验"
python3 "$HERE/tools/check_image.py" --img "$HERE/dist/Mu-pista.img"
