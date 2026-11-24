#!/usr/bin/env bash
# 宿主机侧自检：镜像结构、DTB、FD、overlay 完整性。
# 用法: ./scripts/test_host.sh [boot.img]
set -uo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-"$HERE/dist/Mu-pista.img"}
FAIL=0

say() { printf '%-34s %s\n' "$1" "$2"; }
ok()  { say "$1" "OK   $2"; }
bad() { say "$1" "FAIL $2"; FAIL=$((FAIL+1)); }

echo "== 0. overlay 静态检查"
if python3 "$HERE/tools/verify_overlay.py" >/tmp/verify.log 2>&1; then
  ok "verify_overlay" "$(tail -1 /tmp/verify.log)"
else
  bad "verify_overlay" "见 /tmp/verify.log"; cat /tmp/verify.log
fi

echo "== 1. boot 镜像结构"
OUT=$(python3 - "$IMG" <<'PY'
import struct, sys, zlib
d = open(sys.argv[1], "rb").read()
fail = 0
def chk(n, c, extra=""):
    global fail
    print(("OK   " if c else "FAIL ") + n + " " + extra)
    if not c: fail += 1

chk("ANDROID! 头", d[:8] == b"ANDROID!", d[:8].decode("latin1"))
ks, _ = struct.unpack_from("<II", d, 8)
chk("header v4", struct.unpack_from("<I", d, 0x28)[0] == 4,
    f"v{struct.unpack_from('<I', d, 0x28)[0]}")

k = d[4096:4096 + ks]
chk("kernel 段为 gzip", k[:2] == b"\x1f\x8b", f"{ks} B")
obj = zlib.decompressobj(16 + zlib.MAX_WBITS)
body = obj.decompress(k)
rest = obj.unused_data

chk("解压后 = bootshim + FD(0x300000)", len(body) in (0x300000, 0x300070),
    f"0x{len(body):x}")
chk("FD 内有 FV", b"_FVH" in body[:0x1000], f"FVH@0x{body.find(b'_FVH')-0x28:x}")
chk("尾部追加 DTB", rest[:4] == b"\xd0\x0d\xfe\xed", f"{len(rest)} B")
sys.exit(1 if fail else 0)
PY
)
RC=$?
echo "$OUT" | sed 's/^/  /'
[ $RC -eq 0 ] && ok "boot 镜像" "结构正确" || bad "boot 镜像" "结构异常"

echo "== 2. DTB 内容"
DTB="$HERE/overlay/Resources/DTBs/pista.dtb"
if [ -f "$DTB" ] && dtc -I dtb -O dts "$DTB" >/tmp/pista.dts 2>/dev/null; then
  for pat in AB849 gpio-keys key_vol_down pmk8350-pwrkey; do
    if grep -q "$pat" /tmp/pista.dts; then ok "DTB 节点" "$pat"; else bad "DTB 节点" "$pat 缺失"; fi
  done
  if grep -q "oplus,project-id" /tmp/pista.dts; then ok "DTB 项目号" "0x6018"; else bad "DTB 项目号" "缺失"; fi
else
  bad "DTB" "缺失或 dtc 解析失败"
fi

echo "== 3. 原厂回滚素材"
for f in boot.img dtbo.img vbmeta.img; do
  if [ -s "$HERE/dist/stock/$f" ]; then ok "stock/$f" "$(stat -c%s "$HERE/dist/stock/$f") B"
  else bad "stock/$f" "缺失"; fi
done

echo
if [ "$FAIL" -eq 0 ]; then echo "宿主机自检全部通过，可以上机测试。"
else echo "有 $FAIL 项失败，先别上机。"; fi
exit "$FAIL"
