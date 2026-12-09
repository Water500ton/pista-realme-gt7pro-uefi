#!/usr/bin/env python3
"""Offline validation of the committed pista ACPI artifacts.

Runs without EDK2, without a phone and without `iasl` (the DSDT is checked as
the committed binary).  It re-derives the board facts from the checked-in stock
device tree, so a regenerated table set that drifts from the DTB fails here.

    python3 -m unittest discover -s tests -v
"""

import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import build_acpi  # noqa: E402  (path set up above)

HEADER = ROOT / "overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/AcpiTables.h"


def load_tables():
    if not HEADER.is_file():
        raise unittest.SkipTest(f"missing {HEADER}; run tools/build_acpi.py")
    return build_acpi.header_arrays(HEADER.read_text())


class AcpiTablesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tables = load_tables()
        cls.facts = build_acpi.read_board_facts()

    # -- generic ---------------------------------------------------------
    def test_all_tables_are_well_formed(self):
        expected = {
            "mPistaFadt": b"FACP",
            "mPistaMadt": b"APIC",
            "mPistaGtdt": b"GTDT",
            "mPistaPptt": b"PPTT",
            "mPistaDsdt": b"DSDT",
        }
        self.assertEqual(set(self.tables), set(expected))
        for name, signature in expected.items():
            data = self.tables[name]
            with self.subTest(table=name):
                self.assertEqual(data[0:4], signature)
                self.assertEqual(struct.unpack_from("<I", data, 4)[0], len(data))
                self.assertEqual(sum(data) & 0xFF, 0, "checksum must be zero")

    # -- FADT ------------------------------------------------------------
    def test_fadt_is_hardware_reduced_psci(self):
        fadt = self.tables["mPistaFadt"]
        self.assertEqual(len(fadt), 276)  # ACPI 6.x FADT length
        self.assertEqual(fadt[8], 6)      # revision
        self.assertEqual(fadt[0x2D], 8)   # tablet profile
        flags = struct.unpack_from("<I", fadt, 0x70)[0]
        self.assertTrue(flags & 0x00100000, "HARDWARE_REDUCED_ACPI")
        self.assertTrue(flags & 0x00200000, "LOW_POWER_S0_IDLE_CAPABLE")
        self.assertFalse(flags & 0x00000400, "no fabricated reset register")
        arm_flags = struct.unpack_from("<H", fadt, 0x81)[0]
        self.assertEqual(arm_flags & 0x1, 1, "PSCI compliant")
        self.assertEqual(arm_flags & 0x2, 0, "PSCI conduit must be SMC (not HVC)")
        # DSDT pointers are patched by the application at runtime
        self.assertEqual(struct.unpack_from("<I", fadt, 0x28)[0], 0)
        self.assertEqual(struct.unpack_from("<Q", fadt, 0x8C)[0], 0)

    # -- MADT ------------------------------------------------------------
    def test_madt_describes_every_cpu(self):
        madt = self.tables["mPistaMadt"]
        self.assertEqual(len(madt), 44 + 8 * 80 + 24)
        self.assertEqual(madt[8], 5)  # MADT revision for GICv3/ITS era
        self.assertEqual(struct.unpack_from("<I", madt, 36)[0], 0)  # local APIC address
        self.assertEqual(struct.unpack_from("<I", madt, 40)[0], 0)  # flags

        off = 44
        for index, cpu in enumerate(self.facts["cpus"]):
            self.assertEqual(madt[off], 0x0B, "GICC subtable expected")
            self.assertEqual(madt[off + 1], 0x50)
            cpunum, uid, en = struct.unpack_from("<III", madt, off + 4)
            self.assertEqual(cpunum, index, "CPU interface numbers must be 0..7")
            self.assertEqual(uid, index, "processor UID must match DSDT _UID")
            self.assertEqual(en & 1, 1, "processor must be enabled")
            gsiv = struct.unpack_from("<I", madt, off + 20)[0]
            self.assertEqual(gsiv, 23, "performance interrupt = PPI 7 -> GSIV 23")
            rd_base = struct.unpack_from("<Q", madt, off + 60)[0]
            self.assertEqual(rd_base, self.facts["gicr_base"] + index * self.facts["gicr_stride"])
            mpidr = struct.unpack_from("<Q", madt, off + 68)[0]
            self.assertEqual(mpidr, cpu["mpidr"], f"MPIDR mismatch for {cpu['name']}")
            eff = madt[off + 76]
            self.assertEqual(eff, 0 if index < 6 else 1, "efficiency class must follow clusters")
            off += 80

        self.assertEqual(madt[off], 0x0C, "GICD subtable expected")
        self.assertEqual(madt[off + 1], 24)
        self.assertEqual(struct.unpack_from("<Q", madt, off + 8)[0], self.facts["gicd_base"])
        self.assertEqual(madt[off + 20], 3, "GIC version 3")
        self.assertEqual(off + 24, len(madt))

    def test_madt_redistributor_window_fits(self):
        """Every GICC redistributor base must lie inside the DTB GICR region."""
        gicr = self.facts["gicr_base"]
        size = self.facts["gicr_size"]
        last = gicr + (len(self.facts["cpus"]) - 1) * self.facts["gicr_stride"]
        self.assertGreaterEqual(last, gicr)
        # 8 frames x 0x40000 exactly fill the 2 MiB GICR window in pista.dts
        self.assertLessEqual(last + self.facts["gicr_stride"], gicr + size)

    # -- GTDT ------------------------------------------------------------
    def test_gtdt_matches_arch_timer_ppis(self):
        gtdt = self.tables["mPistaGtdt"]
        self.assertEqual(len(gtdt), 96)
        self.assertEqual(gtdt[8], 2)
        self.assertEqual(struct.unpack_from("<Q", gtdt, 0x50)[0], 0xFFFFFFFFFFFFFFFF)
        self.assertEqual(struct.unpack_from("<I", gtdt, 0x58)[0], 0, "no platform timers")

        for slot in range(4):
            irq, _flags = self.facts["timer_ppi"][slot]
            gsiv, flags = struct.unpack_from("<II", gtdt, 0x30 + slot * 8)
            self.assertEqual(gsiv, irq + 16, f"timer {slot}: PPI {irq} -> GSIV {irq + 16}")
            self.assertEqual(flags, 0x4, "always-on flag matches vendor firmware")

    # -- DSDT ------------------------------------------------------------
    def test_dsdt_declares_the_same_cpus(self):
        dsdt = self.tables["mPistaDsdt"]
        self.assertEqual(dsdt.count(b"ACPI0007"), 8)
        uids = []
        for m in __import__("re").finditer(rb"\x08_UID", dsdt):
            op = dsdt[m.end()]
            if op == 0x00:
                uids.append(0)
            elif op == 0x01:
                uids.append(1)
            elif op == 0x0A:
                uids.append(dsdt[m.end() + 1])
            else:
                self.fail(f"unexpected _UID encoding 0x{op:02X}")
        self.assertEqual(uids[:8], list(range(8)))

    # -- staging ---------------------------------------------------------
    def test_tables_are_linkable_in_one_page(self):
        """The application allocates one ACPI-reclaim block; keep it under 4K."""
        total = 36 + (36 + 4 * 4) + (36 + 4 * 8) + sum(len(t) for t in self.tables.values()) + 7 * 16
        self.assertLess(total, 4096)

    def test_dsdt_declares_ufs_and_touch_devices(self):
        """UFS0 (PIST0001), TS00 (PIST0002), and USBD (PIST0003) match win-drivers/."""
        dsdt = self.tables["mPistaDsdt"]
        for expected in (b"UFS0", b"PIST0001", b"TS00", b"PIST0002", b"USBD", b"PIST0003"):
            self.assertIn(expected, dsdt, f"missing expected ACPI identifier {expected!r}")
        for forbidden in (b"QCOM24A5", b"PNP0A08", b"ACPI0016", b"XHCI", b"PNP0C0A"):
            self.assertNotIn(forbidden, dsdt, f"{forbidden!r} must not be declared")


if __name__ == "__main__":
    unittest.main()
