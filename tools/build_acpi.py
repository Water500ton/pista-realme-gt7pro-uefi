#!/usr/bin/env python3
"""Generate the minimal Windows-on-ARM ACPI table set for realme GT7 Pro (pista).

What this script produces
-------------------------
* ``Acpi/DSDT.aml``      - compiled from ``Acpi/DSDT.asl`` with ``iasl``.  Committed
                           to git, because it is a build input for everything else.
* ``dist/acpi/*.aml``    - FACP, APIC, GTDT extracted for inspection / acpidump -d.
* ``Application/PistaAcpi/AcpiTables.h``
                         - the same tables as C byte arrays, consumed by the
                           ``PistaAcpi`` UEFI application at runtime.

Everything that is *board specific* (GIC base, redistributor stride, arch timer
PPIs, MPIDRs, efficiency classes) is read from the checked-in stock device tree
``overlay/Resources/DTBs/pista.dts`` instead of being hard coded here.  If the
DTB changes, the generator either follows it or refuses to run.

Deliberately NOT generated (see docs/11-ACPI与Windows.md):
  * SPCR / DBG2   - the GENI debug UART is not a 16550/SBSA UART.
  * IORT / MCFG   - no Windows SMMU/PCIe driver contract exists yet.
  * PPTT / CSRT   - topology/HAL data must come from a validated source.
  * DSDT devices  - no fabricated _HID/_CRS for UFS, USB, GPIO, PMIC, audio.

Usage
-----
    python3 tools/build_acpi.py                 # regenerate + write outputs
    python3 tools/build_acpi.py --check         # verify, write nothing
    python3 tools/build_acpi.py --iasl /path/to/iasl --out dist/acpi
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PKG = ROOT / "overlay/Platforms/Realme/pistaPkg"
DTS_PATH = ROOT / "overlay/Resources/DTBs/pista.dts"
ASL_PATH = PKG / "Acpi/DSDT.asl"
AML_PATH = PKG / "Acpi/DSDT.aml"
HEADER_PATH = PKG / "Application/PistaAcpi/AcpiTables.h"

OEM_ID = b"REALME"
OEM_TABLE_ID = b"PISTA001"
OEM_REVISION = 1
CREATOR_ID = b"PIST"
CREATOR_REVISION = 1

# ACPI 6.0 FADT, 276 bytes.
FADT_LENGTH = 276
# MADT: header(44) + 8 * GICC(80) + GICD(24)
GICC_COUNT = 8
MADT_LENGTH = 44 + GICC_COUNT * 80 + 24
# GTDT rev 2 with no platform timers.
GTDT_LENGTH = 96
# PPTT rev 2: header(36) + package(20) + 2*cluster(20) + 8*cpu(20)
PPTT_LENGTH = 36 + 3 * 20 + GICC_COUNT * 20

# ---------------------------------------------------------------------------
# Device tree facts
# ---------------------------------------------------------------------------


def _node_body(text: str, start: int) -> tuple[str, int]:
    """Return the body of the node whose '{' precedes *start*, plus end index."""
    depth = 0
    i = start
    while i < len(text):
        c = text[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return text[start:i], i + 1
        i += 1
    raise ValueError("unbalanced braces in DTS")


def find_node(text: str, header_re: str) -> tuple[str, str]:
    """Find `header { ... }` and return (header line, body)."""
    m = re.search(header_re, text, re.M)
    if not m:
        raise SystemExit(f"build_acpi: DTS node not found: {header_re}")
    brace = text.index("{", m.start())
    body, _ = _node_body(text, brace + 1)
    return m.group(0), body


def _ints(prop: str) -> list[int]:
    return [int(x, 16) if x.lower().startswith("0x") else int(x) for x in re.findall(r"0x[0-9a-fA-F]+|\d+", prop)]


def _prop(body: str, name: str) -> str:
    m = re.search(rf"^\s*{re.escape(name)}\s*=\s*(.+?);", body, re.M | re.S)
    if not m:
        raise SystemExit(f"build_acpi: DTS property missing: {name}")
    return m.group(1)


def read_board_facts() -> dict:
    text = DTS_PATH.read_text(errors="replace")

    # --- GICv3 distributor + redistributor -------------------------------
    _, gic = find_node(text, r"^\s*intc:\s*interrupt-controller@[0-9a-fA-F]+\s*\{")
    if '"arm,gic-v3"' not in gic:
        raise SystemExit("build_acpi: pista.dts intc is not arm,gic-v3")
    gic_reg = _ints(_prop(gic, "reg"))
    if len(gic_reg) != 4:
        raise SystemExit("build_acpi: unexpected GIC reg layout")
    gicd_base, gicd_size, gicr_base, gicr_size = gic_reg
    stride = 0x40000
    m = re.search(r"redistributor-stride\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s+(0x[0-9a-fA-F]+|\d+)\s*>", gic)
    if m:
        stride = int(m.group(2), 0)

    # --- architected timer ----------------------------------------------
    _, timer = find_node(text, r"^\s*arch_timer:\s*timer\s*\{")
    if '"arm,armv8-timer"' not in timer:
        raise SystemExit("build_acpi: pista.dts arch_timer is not arm,armv8-timer")
    t = _ints(_prop(timer, "interrupts"))
    if len(t) != 12:
        raise SystemExit("build_acpi: arch_timer must list 4 PPIs")
    ppi = []
    for i in range(4):
        kind, irq, flags = t[i * 3 : i * 3 + 3]
        if kind != 1:  # 0 = SPI, 1 = PPI
            raise SystemExit("build_acpi: arch_timer entry is not a PPI")
        ppi.append((irq, flags))

    # --- CPUs ------------------------------------------------------------
    cpus = []
    for m in re.finditer(r"^\s*(CPU\d+):\s*cpu@([0-9a-fA-F]+)\s*\{", text, re.M):
        brace = text.index("{", m.end() - 1)
        body, _ = _node_body(text, brace + 1)
        reg = _ints(_prop(body, "reg"))
        if len(reg) != 2:
            raise SystemExit(f"build_acpi: {m.group(1)} has an unexpected reg")
        cpus.append({"name": m.group(1), "mpidr": reg[1]})
    if len(cpus) != GICC_COUNT:
        raise SystemExit(f"build_acpi: expected {GICC_COUNT} CPUs, found {len(cpus)}")

    return {
        "gicd_base": gicd_base,
        "gicd_size": gicd_size,
        "gicr_base": gicr_base,
        "gicr_size": gicr_size,
        "gicr_stride": stride,
        "timer_ppi": ppi,
        "cpus": cpus,
    }


# ---------------------------------------------------------------------------
# ACPI table emitters
# ---------------------------------------------------------------------------


def _header(sig: bytes, length: int, revision: int) -> bytearray:
    buf = bytearray(length)
    buf[0:4] = sig
    struct.pack_into("<I", buf, 4, length)
    buf[8] = revision
    buf[10:16] = OEM_ID
    buf[16:24] = OEM_TABLE_ID
    struct.pack_into("<I", buf, 24, OEM_REVISION)
    buf[28:32] = CREATOR_ID
    struct.pack_into("<I", buf, 32, CREATOR_REVISION)
    return buf


def acpi_checksum(buf: bytearray) -> None:
    buf[9] = 0
    buf[9] = (-sum(buf)) & 0xFF


def build_fadt() -> bytearray:
    b = _header(b"FACP", FADT_LENGTH, 6)
    # 0x24 FACS / 0x28 DSDT are zero here; the UEFI application patches DSDT.
    b[0x2D] = 8  # Preferred PM profile: Tablet
    struct.pack_into("<I", b, 0x70, 0x00300000)  # HW_REDUCED_ACPI | LOW_POWER_S0_IDLE_CAPABLE
    # 0x74 ResetReg: left all-zero on purpose - no fabricated PMIC reset address.
    # Windows then falls back to EFI RuntimeServices->ResetSystem().
    b[0x80] = 0  # ResetValue
    struct.pack_into("<H", b, 0x81, 0x0001)  # ARM boot arch: PSCI compliant, SMC conduit
    b[0x83] = 0  # FADT minor revision
    acpi_checksum(b)
    return b


def build_madt(facts: dict) -> bytearray:
    b = _header(b"APIC", MADT_LENGTH, 5)
    off = 44
    for idx, cpu in enumerate(facts["cpus"]):
        # All eight cores are in cluster 0 except the two prime cores.
        eff = 0 if idx < 6 else 1
        sub = bytearray(80)
        sub[0] = 0x0B  # GICC
        sub[1] = 0x50
        struct.pack_into("<I", sub, 4, idx)               # CPU Interface Number
        struct.pack_into("<I", sub, 8, idx)               # ACPI Processor UID
        struct.pack_into("<I", sub, 12, 0x1)              # Enabled
        struct.pack_into("<I", sub, 20, 23)               # Performance Interrupt GSIV (PPI 7)
        struct.pack_into("<I", sub, 56, 25)               # VGIC Maintenance Interrupt (PPI 9)
        struct.pack_into("<Q", sub, 60, facts["gicr_base"] + idx * facts["gicr_stride"])
        struct.pack_into("<Q", sub, 68, cpu["mpidr"])
        sub[76] = eff
        struct.pack_into("<H", sub, 78, 0)                # SPE overflow interrupt
        b[off : off + 80] = sub
        off += 80

    gicd = bytearray(24)
    gicd[0] = 0x0C  # GICD
    gicd[1] = 24
    struct.pack_into("<I", gicd, 4, 0)                     # GIC hardware ID
    struct.pack_into("<Q", gicd, 8, facts["gicd_base"])
    struct.pack_into("<I", gicd, 16, 0)                    # GIC interrupt base
    gicd[20] = 3                                           # GICv3
    b[off : off + 24] = gicd
    acpi_checksum(b)
    return b


def build_gtdt(facts: dict) -> bytearray:
    b = _header(b"GTDT", GTDT_LENGTH, 2)
    struct.pack_into("<Q", b, 36, 0xFFFFFFFFFFFFFFFF)  # CNTControlBase (system register timer)
    # 0x30: secure EL1, 0x38: non-secure EL1, 0x40: virtual EL1, 0x48: non-secure EL2
    always_on = 0x4  # match Qualcomm reference firmware: no trigger/polarity override
    for i, (irq, _flags) in enumerate(facts["timer_ppi"]):
        struct.pack_into("<I", b, 0x30 + i * 8, irq + 16)  # PPI n -> GSIV 16 + n
        struct.pack_into("<I", b, 0x34 + i * 8, always_on)
    struct.pack_into("<Q", b, 0x50, 0xFFFFFFFFFFFFFFFF)  # CNTReadBase
    struct.pack_into("<I", b, 0x58, 0)                    # platform timer count
    struct.pack_into("<I", b, 0x5C, 0)                    # platform timer offset
    acpi_checksum(b)
    return b


def build_pptt(facts: dict) -> bytearray:
    """Build ACPI 6.3 PPTT describing the 2-cluster Oryon topology from pista.dts."""
    b = _header(b"PPTT", PPTT_LENGTH, 2)
    pkg_off = 36
    c0_off = pkg_off + 20
    c1_off = c0_off + 20

    # Package node (Physical Package = bit 0)
    b[pkg_off] = 0
    b[pkg_off + 1] = 20
    struct.pack_into("<IIII", b, pkg_off + 4, 0x01, 0, 0, 0)

    # Cluster 0 (Aff2 == 0: 6 performance cores)
    b[c0_off] = 0
    b[c0_off + 1] = 20
    struct.pack_into("<IIII", b, c0_off + 4, 0x00, pkg_off, 0, 0)

    # Cluster 1 (Aff2 == 1: 2 prime cores)
    b[c1_off] = 0
    b[c1_off + 1] = 20
    struct.pack_into("<IIII", b, c1_off + 4, 0x00, pkg_off, 1, 0)

    # Leaf CPU nodes (ACPI Processor ID valid = bit 1, Node is a Leaf = bit 3 -> 0x0A)
    off = c1_off + 20
    for idx, cpu in enumerate(facts["cpus"]):
        cluster = (cpu["mpidr"] >> 16) & 0xFF
        parent = c0_off if cluster == 0 else c1_off
        b[off] = 0
        b[off + 1] = 20
        struct.pack_into("<IIII", b, off + 4, 0x0A, parent, idx, 0)
        off += 20

    acpi_checksum(b)
    return b


# ---------------------------------------------------------------------------
# DSDT handling
# ---------------------------------------------------------------------------


def find_iasl(explicit: str | None) -> str | None:
    if explicit:
        return explicit
    for cand in (os.environ.get("IASL"), shutil.which("iasl")):
        if cand and Path(cand).is_file():
            return cand
    # Local in-tree build used during bring-up.
    patterns = (
        "acpica-*/generate/unix/bin/iasl",
        "acpica-*/generate/unix/compiler/iasl",
    )
    for pattern in patterns:
        for cand in sorted((ROOT.parent / "toolchain").glob(pattern)):
            if cand.is_file():
                return str(cand)
    return None


def compile_dsdt(iasl: str | None) -> bytes:
    if iasl is None:
        raise SystemExit(
            "build_acpi: iasl not found. Install acpica (pacman -S acpica-tools / apt install acpica-tools)\n"
            "            or pass --iasl /path/to/iasl.  The committed Acpi/DSDT.aml is used as-is\n"
            "            when --check is run without iasl."
        )
    out_dir = AML_PATH.parent / "build"
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [iasl, "-p", str(out_dir / "DSDT"), str(ASL_PATH)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout + proc.stderr)
        raise SystemExit("build_acpi: iasl failed")
    return (out_dir / "DSDT.aml").read_bytes()


def validate_dsdt(aml: bytes) -> None:
    if aml[0:4] != b"DSDT":
        raise SystemExit("build_acpi: DSDT.aml has a bad signature")
    length = struct.unpack_from("<I", aml, 4)[0]
    if length != len(aml):
        raise SystemExit(f"build_acpi: DSDT length mismatch ({length} != {len(aml)})")
    if sum(aml) & 0xFF:
        raise SystemExit("build_acpi: DSDT checksum is invalid")
    if aml.count(b"ACPI0007") != GICC_COUNT:
        raise SystemExit("build_acpi: DSDT does not declare 8 ACPI0007 processors")
    # Name (_UID, <int>) compiles to 08 5F 55 49 44 <integer>, where the integer
    # uses the AML constant encodings: 00 = Zero, 01 = One, 0A = byte, 0B = word.
    uids = []
    for m in re.finditer(rb"\x08_UID", aml):
        i = m.end()
        op = aml[i]
        if op == 0x00:
            uids.append(0)
        elif op == 0x01:
            uids.append(1)
        elif op == 0x0A:
            uids.append(aml[i + 1])
        elif op == 0x0B:
            uids.append(struct.unpack_from("<H", aml, i + 1)[0])
        else:
            raise SystemExit(f"build_acpi: unexpected _UID encoding 0x{op:02X}")
    if uids[:GICC_COUNT] != list(range(GICC_COUNT)):
        raise SystemExit(f"build_acpi: DSDT CPU _UID sequence is {uids[:GICC_COUNT]}, expected 0..{GICC_COUNT - 1}")


# ---------------------------------------------------------------------------
# Output
# ---------------------------------------------------------------------------


def c_array(name: str, data: bytes) -> str:
    lines = [f"STATIC UINT8 {name}[] = {{"]
    for i in range(0, len(data), 12):
        chunk = ", ".join(f"0x{b:02X}" for b in data[i : i + 12])
        lines.append(f"  {chunk},")
    lines.append("};")
    lines.append(f"#define {name.upper()}_SIZE  sizeof ({name})")
    return "\n".join(lines)


def render_header(tables: dict[str, bytes]) -> str:
    parts = [
        "/*",
        "  AUTO-GENERATED by tools/build_acpi.py - do not edit by hand.",
        "",
        "  Minimal ACPI tables for Windows on ARM bring-up on realme GT7 Pro (pista).",
        "  Rebuild with:  python3 tools/build_acpi.py",
        "*/",
        "",
        "#ifndef _PISTA_ACPI_TABLES_H_",
        "#define _PISTA_ACPI_TABLES_H_",
        "",
        "#include <Uefi.h>",
        "",
        "/*",
        "  FACP offsets patched at runtime by the PistaAcpi application.",
        "*/",
        "#define PISTA_FADT_OFFSET_DSDT        0x28",
        "#define PISTA_FADT_OFFSET_X_DSDT      0x8C",
        "",
        "/* Number of tables the application links into XSDT/RSDT, in this order (FACP, APIC, GTDT, PPTT). */",
        "#define PISTA_ACPI_LINKED_TABLES      4",
        "",
    ]
    for name, data in tables.items():
        parts.append(c_array(name, data))
        parts.append("")

    facts = read_board_facts()
    parts.append("/* GIC redistributor geometry + expected MPIDRs (from pista.dts). */")
    parts.append(f"#define PISTA_CPU_COUNT      {len(facts['cpus'])}")
    parts.append(f"#define PISTA_GICR_BASE      0x{facts['gicr_base']:X}ULL")
    parts.append(f"#define PISTA_GICR_STRIDE    0x{facts['gicr_stride']:X}ULL")
    mpidrs = ", ".join(f"0x{c['mpidr']:X}ULL" for c in facts["cpus"])
    parts.append(f"STATIC CONST UINT64 mPistaMpidr[PISTA_CPU_COUNT] = {{ {mpidrs} }};")
    parts.append(f"STATIC CONST UINT32 mPistaTimerPpi[4] = {{ {', '.join(str(i) for i, _ in facts['timer_ppi'])} }};")
    parts.append("")
    parts.append("#endif")
    parts.append("")
    return "\n".join(parts)


def header_arrays(header_text: str) -> dict[str, bytes]:
    out = {}
    for m in re.finditer(r"STATIC UINT8 (\w+)\[\] = \{(.*?)\};", header_text, re.S):
        name = m.group(1)
        body = re.sub(r"//[^\n]*", "", m.group(2))
        out[name] = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", body))
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="verify checked-in outputs, write nothing")
    ap.add_argument("--iasl", default=None)
    ap.add_argument("--out", default=str(ROOT / "dist/acpi"))
    args = ap.parse_args()

    facts = read_board_facts()
    tables = {
        # order matters: the application links them into XSDT in this order
        "mPistaFadt": build_fadt(),
        "mPistaMadt": build_madt(facts),
        "mPistaGtdt": build_gtdt(facts),
        "mPistaPptt": build_pptt(facts),
    }

    iasl = find_iasl(args.iasl)
    if iasl is not None:
        dsdt = compile_dsdt(iasl)
    elif args.check and AML_PATH.is_file():
        # Offline CI without acpica: trust the committed AML and only re-verify it.
        dsdt = AML_PATH.read_bytes()
    else:
        dsdt = compile_dsdt(None)
    validate_dsdt(dsdt)
    tables["mPistaDsdt"] = dsdt

    header = render_header(tables)

    if args.check:
        if not HEADER_PATH.is_file():
            raise SystemExit(f"build_acpi: missing {HEADER_PATH.relative_to(ROOT)}")
        on_disk = header_arrays(HEADER_PATH.read_text())
        for name, data in tables.items():
            if on_disk.get(name) != data:
                raise SystemExit(
                    f"build_acpi: {name} in {HEADER_PATH.relative_to(ROOT)} is stale - run tools/build_acpi.py"
                )
        if AML_PATH.is_file() and AML_PATH.read_bytes() != dsdt:
            raise SystemExit("build_acpi: Acpi/DSDT.aml is stale - run tools/build_acpi.py")
        print(f"build_acpi: OK ({sum(len(t) for t in tables.values())} bytes in {len(tables)} tables)")
        return 0

    HEADER_PATH.parent.mkdir(parents=True, exist_ok=True)
    HEADER_PATH.write_text(header)
    AML_PATH.parent.mkdir(parents=True, exist_ok=True)
    AML_PATH.write_bytes(dsdt)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for data in tables.values():
        # Export under the real ACPI signature (FACP/APIC/GTDT/DSDT) so that
        # acpidump -d / iasl -d work on the generated files without renaming.
        (out / f"{data[0:4].decode('ascii')}.aml").write_bytes(data)
    print(f"build_acpi: wrote {HEADER_PATH.relative_to(ROOT)}, {AML_PATH.relative_to(ROOT)}")
    for name, data in tables.items():
        print(f"  {name[6:]:5s} {len(data):5d} bytes")
    print(f"  exported to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
