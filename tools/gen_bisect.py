#!/usr/bin/env python3
"""Generate a filtered APRIORI/DXE include set for bisecting Qcom drivers.

Env: TAG=<name> KEEP=<comma separated Binary driver list>
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import make_port as M  # noqa: E402

CORE_SRC = {
    "DxeMain.inf", "Pcd.inf", "ReportStatusCodeRouterRuntimeDxe.inf",
    "StatusCodeHandlerRuntimeDxe.inf", "CpuDxe.inf", "RuntimeDxe.inf",
    "SecurityStubDxe.inf", "WatchdogTimer.inf", "CapsuleRuntimeDxe.inf",
    "VariableRuntimeDxe.inf", "EmbeddedMonotonicCounter.inf",
    "ResetSystemRuntimeDxe.inf", "RealTimeClockRuntimeDxe.inf", "MetronomeDxe.inf",
    "HiiDatabaseDxe.inf", "ArmGicDxe.inf", "TimerDxe.inf", "BdsDxe.inf",
    "PrintDxe.inf", "ConPlatformDxe.inf", "ConSplitterDxe.inf",
    "GraphicsConsoleDxe.inf", "SimpleTextInOutSerial.inf", "DevicePathDxe.inf",
    "DiskIoDxe.inf", "PartitionDxe.inf", "Fat.inf", "EnglishDxe.inf",
}


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    os.chdir(root)
    keep = set(filter(None, os.environ.get("KEEP", "").split(",")))
    tag = os.environ.get("TAG", "v")
    inv = M.load_inventory(root, os.environ.get("BINDIR", "out/pista_binaries_ota"))

    def filt(entries):
        out = []
        for k, p in entries:
            if k == M.RAW:
                out.append((k, p))
            elif k == M.SRC and p.split("/")[-1] in CORE_SRC:
                out.append((k, p))
            elif k == M.BIN and p in keep:
                out.append((k, p))
        return out

    ap = filt(M.APRIORI)
    dx = filt(M.DXE)
    bindir = os.environ.get("BINDIR", "out/pista_binaries_ota")
    if "Ebl" in keep and (M.BIN, "Ebl") not in dx:
        dx.append((M.BIN, "Ebl"))
    dx.append((M.SRC, "ShellPkg/Application/Shell/Shell.inf"))
    dx.append((M.SRC, "pistaPkg/Application/PistaMini/PistaMini.inf"))
    pkg = "Mu-Silicium/Platforms/Realme/pistaPkg"
    open(pkg + "/Include/APRIORI.inc", "w").write(
        "APRIORI DXE {\n" + M.gen_inc(ap, inv, tag + " APRIORI") + "}\n")
    text = M.gen_inc(dx, inv, tag + " DXE")
    mark = os.environ.get("MARK_DRIVER", "")
    if mark:
        lines = text.splitlines()
        out = []
        for ln in lines:
            if ("/" + mark + "/" + mark + ".inf") in ln:
                out.append("  INF pistaPkg/Drivers/PistaMarkA/PistaMarkA.inf")
                out.append(ln)
                out.append("  INF pistaPkg/Drivers/PistaMarkB/PistaMarkB.inf")
            else:
                out.append(ln)
        text = "\n".join(out) + "\n"
    open(pkg + "/Include/DXE.inc", "w").write(text)
    print(tag, "dxe", len(dx))


if __name__ == "__main__":
    main()
