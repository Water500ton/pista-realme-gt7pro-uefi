#
# Classic AcpiTableDxe/AcpiPlatformDxe path stays disabled on purpose.
#
# Publishing ACPI unconditionally makes Linux arm64 prefer ACPI over the device
# tree, which would break the existing Android and ESP Linux boots.  Instead the
# PistaAcpi application (Application/PistaAcpi) installs RSDP/RSDT/XSDT plus
# FADT/MADT/GTDT/DSDT at runtime, only on the Windows boot path.
#
# See docs/11-ACPI与Windows.md and tools/build_acpi.py.
#
