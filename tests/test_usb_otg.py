#!/usr/bin/env python3
"""Execute fault injections against the actual resident OTG driver C.

No phone, fastboot, PMIC access, firmware build, or source-text assertions.
Requires clang and real EDK2 MdePkg headers (normally the Mu_Basecore checkout).
Override their location with PISTA_MDE_INCLUDE=/path/to/MdePkg/Include.

Run from the repository root:
    python3 -m unittest discover -s tests -p test_usb_otg.py -v

The harness uses x64 EFI ABI, UTF-16 wchar, and actual EFI_STATUS definitions.
Each test launches a fresh process so driver static storage cannot leak between
scenarios. Compilation failure is a test error; missing prerequisites explicitly
skip the class rather than replacing the real headers with approximations.
"""

import os
from pathlib import Path
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def mde_include():
    override = os.environ.get("PISTA_MDE_INCLUDE")
    candidates = [Path(override)] if override else [
        ROOT / "Mu-Silicium/Mu_Basecore/MdePkg/Include",
        ROOT.parent / "edk-mde/MdePkg/Include",
    ]
    return next((p for p in candidates if (p / "Uefi.h").is_file()
                 and (p / "X64/ProcessorBind.h").is_file()), None)


class UsbOtgHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if platform.machine().lower() not in ("x86_64", "amd64"):
            raise unittest.SkipTest("the real X64 EFI ABI host harness requires x86_64")
        compiler = shutil.which(os.environ.get("CC", "clang"))
        if not compiler:
            raise unittest.SkipTest("clang is required for the real-driver host harness")
        include = mde_include()
        if include is None:
            raise unittest.SkipTest("missing MdePkg headers; set PISTA_MDE_INCLUDE")
        cls.temp = tempfile.TemporaryDirectory(prefix="pista-usb-otg-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / "usb_otg_host"
        command = [
            compiler, "-std=c11", "-fshort-wchar",
            "-DEFIAPI=__attribute__((ms_abi))",
            "-I", str(include), "-I", str(include / "X64"),
            "-g", "-O1", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-parameter", "-Wno-missing-field-initializers",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            str(ROOT / "tests/usb_otg_host.c"), "-o", str(cls.binary),
        ]
        built = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=60)
        if built.returncode:
            raise AssertionError("real OTG driver failed to compile:\n" + built.stdout + built.stderr)

    def run_case(self, name):
        result = subprocess.run([str(self.binary), name], cwd=ROOT, capture_output=True,
                                text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f"PASS {name}:", result.stdout)

    def test_success_ack_then_voltage_then_host_and_reverse_stop(self):
        self.run_case("success")

    def test_cid_zero_does_not_change_or_restore_typec(self):
        self.run_case("cid-zero")

    def test_external_online_never_writes(self):
        self.run_case("external-online")

    def test_external_voltage_never_writes(self):
        self.run_case("external-voltage")

    def test_existing_foreign_boost_is_untouched(self):
        self.run_case("foreign-boost")

    def test_external_vbus_appears_before_enable(self):
        self.run_case("external-race")

    def test_remote_enable_error_rolls_back_without_host(self):
        self.run_case("remote-enable-error")

    def test_lost_enable_ack_still_sends_off_and_fresh_get(self):
        self.run_case("lost-enable-ack")

    def test_uncompleted_tx_buffer_is_not_reused(self):
        self.run_case("held-enable-buffer")

    def test_wrong_owner_is_not_an_ack(self):
        self.run_case("bad-owner")

    def test_wrong_type_is_not_an_ack(self):
        self.run_case("bad-type")

    def test_wrong_opcode_is_not_an_ack(self):
        self.run_case("bad-opcode")

    def test_wrong_property_is_not_an_ack(self):
        self.run_case("bad-property")

    def test_truncated_header_is_not_an_ack(self):
        self.run_case("short-header")

    def test_missing_property_is_not_a_successful_ack(self):
        self.run_case("short-property")

    def test_short_reply_is_not_a_successful_ack(self):
        self.run_case("short-reply")

    def test_oversize_reply_is_not_a_successful_ack(self):
        self.run_case("oversize-reply")

    def test_current_limit_failure_restores_configuration(self):
        self.run_case("current-failure")

    def test_host_failure_switches_power_off(self):
        self.run_case("host-failure")

    def test_enable_ack_with_low_voltage_never_starts_host(self):
        self.run_case("voltage-low")

    def test_enable_ack_with_high_voltage_never_starts_host(self):
        self.run_case("voltage-high")

    def test_async_close_retains_callbacks_and_blocks_reopen(self):
        self.run_case("async-close")

    def test_late_close_ack_is_polled_without_sending_close_again(self):
        self.run_case("late-close-poll")

    def test_remote_off_error_retains_retry(self):
        self.run_case("off-error")

    def test_stale_set_ack_cannot_replace_fresh_off_readback(self):
        self.run_case("stale-off-ack")

    def test_failed_restore_is_retried_without_rewriting_restored_fields(self):
        self.run_case("restore-failure")

    def test_ebs_callback_shuts_down_and_restores_configuration(self):
        self.run_case("ebs")

    def test_ebs_return_restores_menu_role_but_requires_reboot_for_otg(self):
        self.run_case("ebs-return")

    def test_register_failure_is_not_success(self):
        self.run_case("register-error")

    def test_link_timeout_closes_registration(self):
        self.run_case("link-timeout")

    def test_open_error_closes_registration(self):
        self.run_case("open-error")

    def test_connect_timeout_closes_channel(self):
        self.run_case("connect-timeout")

    def test_rx_intent_failure_closes_channel(self):
        self.run_case("intent-error")

    def test_rx_release_failure_is_not_success(self):
        self.run_case("rx-release-error")

    def test_subscription_type2_ack_uses_stock_28_byte_request(self):
        self.run_case("subscribe-type2")

    def test_subscription_timeout_is_read_only(self):
        self.run_case("subscribe-error")

    def test_wrong_subscription_owner_is_not_an_ack(self):
        self.run_case("subscribe-bad-owner")

    def test_wrong_subscription_opcode_is_not_an_ack(self):
        self.run_case("subscribe-bad-opcode")

    def test_unsupported_snapshot_get_is_read_only(self):
        self.run_case("snapshot-get-error")

    def test_missing_source_notice_never_enables_boost(self):
        self.run_case("no-source")

    def test_wrong_source_owner_never_enables_boost(self):
        self.run_case("source-bad-owner")

    def test_wrong_source_type_never_enables_boost(self):
        self.run_case("source-bad-type")

    def test_wrong_source_opcode_never_enables_boost(self):
        self.run_case("source-bad-opcode")

    def test_short_source_notice_never_enables_boost(self):
        self.run_case("source-short")

    def test_unknown_source_notice_never_enables_boost(self):
        self.run_case("source-unknown")

    def test_source_detach_during_start_rolls_back(self):
        self.run_case("detach-during-start")

    def test_source_detach_timer_shuts_down_active_power(self):
        self.run_case("detach")

    def test_timer_during_request_cannot_overwrite_expected_ack(self):
        self.run_case("timer-reentrant")

    def test_tx_efi_error_retains_buffer_until_late_completion(self):
        self.run_case("tx-efi-error")

    def test_tx_raw_error_retains_buffer_until_late_completion(self):
        self.run_case("tx-raw-error")

    def test_stale_restore_ack_requires_matching_get_readback(self):
        self.run_case("restore-stale-ack")

    def test_delayed_intent_blocks_tx_until_advertisement(self):
        self.run_case("delayed-intent")

    def test_no_remote_intent_never_transmits(self):
        self.run_case("no-intent")

    def test_small_intent_allows_get_but_blocks_subscription(self):
        self.run_case("small-intents")

    def test_tiny_intent_never_transmits(self):
        self.run_case("tiny-intents")


if __name__ == "__main__":
    unittest.main(verbosity=2)
