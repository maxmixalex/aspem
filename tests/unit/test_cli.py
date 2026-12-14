"""Native CLI process contracts; no proprietary firmware is needed."""

import json
import os
import struct
import subprocess
from pathlib import Path

import pytest
from helpers.images import build_nand_boot_image, build_sb_image

from build import BUILD


@pytest.fixture
def cli() -> Path:
    name = "aspem-cli.exe" if os.name == "nt" else "aspem-cli"
    path = BUILD / name
    if not path.is_file():
        pytest.skip("CLI has not been built")
    return path


def invoke(cli: Path, *args: str | Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(cli), *map(str, args)], capture_output=True, text=True, check=False)


def test_cli_help_and_invalid_args(cli: Path) -> None:
    assert invoke(cli, "--help").returncode == 0
    assert invoke(cli, "--version").returncode == 0
    assert invoke(cli, "--sram", "missing.bin", "-1").returncode == 2
    assert invoke(cli, "--sram", "missing.bin", "1", "--nand-profile", "unknown").returncode == 2


def test_cli_state_and_frame(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "program.bin"
    data = bytes.fromhex("0700a0e30810a0e3900102e0feffffea")
    image.write_bytes(data)
    frame = tmp_path / "lcd.pgm"
    result = invoke(cli, "--sram", image, "3", "--json", "--frame", frame)
    assert result.returncode == 0, result.stderr
    state = json.loads(result.stdout)
    assert state["loaded"] and state["completed"]
    assert state["completed_slots"] == 3
    assert state["cpu"]["instructions"] == 3
    assert state["cpu"]["registers"][2] == 56
    assert frame.read_bytes().startswith(b"P5\n256 128\n255\n")
    assert len(frame.read_bytes()) == len(b"P5\n256 128\n255\n") + 32768
    assert image.read_bytes() == data
    assert invoke(cli, "--sram", image, "3", "--frame", frame).returncode == 1


def test_cli_reports_load_failure_as_json(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "bad.sb"
    image.write_bytes(b"not a valid image")
    result = invoke(cli, "--sb", image, "0", "--json")
    assert result.returncode == 1
    state = json.loads(result.stdout)
    assert not state["loaded"]
    assert not state["completed"]
    assert state["error"]


def test_cli_key_schedule(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    result = invoke(
        cli, "--sram", image, "100", "--key", "10:home:20", "--key", "40:2:10", "--json"
    )
    assert result.returncode == 0, result.stderr
    state = json.loads(result.stdout)
    assert state["keys_completed"] == 2
    assert state["completed_slots"] == 100
    assert state["activity"]["clock_running"]
    assert state["serial"]["debug_bytes"] == 0
    for invalid in ("10:no-such-key:5", "10:home:0", "90:enter:20"):
        assert invoke(cli, "--sram", image, "100", "--key", invalid).returncode == 2
    assert (
        invoke(cli, "--sram", image, "100", "--key", "10:home:20", "--key", "20:home:5").returncode
        == 2
    )


def test_cli_external_inputs_and_chord(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    result = invoke(
        cli,
        "--sram",
        image,
        "100",
        "--key",
        "10:shift:50",
        "--key",
        "20:on:20",
        "--key",
        "60:f2:10",
        "--usb",
        "0:on",
        "--usb",
        "80:off",
        "--battery-adc",
        "0:2048",
        "--json",
    )
    assert result.returncode == 0, result.stderr
    state = json.loads(result.stdout)
    assert state["keys_completed"] == 3
    assert state["input_events_completed"] == 9
    assert state["completed_slots"] == 100
    for flag, value in (
        ("--usb", "0:unknown"),
        ("--usb", "101:on"),
        ("--battery-adc", "0:4096"),
        ("--battery-adc", "101:2048"),
    ):
        assert invoke(cli, "--sram", image, "100", flag, value).returncode == 2


def test_cli_rejects_incomplete_raw_nand(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "raw.bin"
    image.write_bytes(bytes(2112))
    result = invoke(cli, "--nand", image, "0", "--nand-format", "stmp3770-ecc4", "--json")
    assert result.returncode == 1
    state = json.loads(result.stdout)
    assert not state["loaded"]
    assert "65536 pages" in state["error"]


def test_cli_usb_probe_is_bounded(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    result = invoke(cli, "--sram", image, "1000000", "--usb-enumerate", "--json")
    assert result.returncode == 1
    state = json.loads(result.stdout)
    assert state["loaded"] and not state["completed"]
    assert state["completed_slots"] == 1000000
    assert not state["usb"]["enumerated"]
    assert state["usb"]["attach_slot"] is None
    assert "budget" in state["error"]
    for flag, value in (("--usb", "0:on"), ("--key", "0:home:1"), ("--battery-adc", "0:2000")):
        assert invoke(cli, "--sram", image, "100", "--usb-enumerate", flag, value).returncode == 2


def test_cli_usb_hotplug_probe_respects_timed_inputs_and_budget(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    result = invoke(
        cli,
        "--sram",
        image,
        "1000000",
        "--key",
        "10:home:20",
        "--battery-adc",
        "40:2048",
        "--usb-enumerate-at",
        "500000",
        "--usb-suspend-resume",
        "--json",
    )
    assert result.returncode == 1  # The fixture never enables a USB device.
    state = json.loads(result.stdout)
    assert state["loaded"] and not state["completed"]
    assert state["completed_slots"] == 1000000
    assert state["keys_completed"] == 1 and state["input_events_completed"] == 3
    assert state["usb"]["attach_slot"] == 500000
    assert not state["usb"]["enumerated"] and not state["usb"]["suspend_resume_verified"]
    assert "budget" in state["error"]
    for args in (
        ("--usb-enumerate-at", "100"),
        ("--usb-enumerate-at", "50", "--usb", "40:on"),
        ("--usb-enumerate-at", "50", "--key", "40:home:20"),
        ("--usb-enumerate-at", "50", "--battery-adc", "51:2048"),
    ):
        assert invoke(cli, "--sram", image, "100", *args).returncode == 2


def test_cli_usb_suspend_resume_requires_working_device(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    result = invoke(cli, "--sram", image, "1000000", "--usb-suspend-resume", "--json")
    assert result.returncode == 1
    state = json.loads(result.stdout)
    assert state["completed_slots"] == 1000000
    assert not state["usb"]["enumerated"]
    assert not state["usb"]["suspend_resume_verified"]
    assert (
        invoke(cli, "--sram", image, "100", "--usb-suspend-resume", "--usb", "0:on").returncode == 2
    )


def test_ocrom_backing_and_unbacked_access(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "read-rom.bin"
    # LDR r0,[pc,#4]; LDR r1,[r0]; B .; literal 0xffff0020.
    image.write_bytes(bytes.fromhex("04009fe5001090e5feffffea2000ffff"))
    missing = invoke(cli, "--sram", image, "3", "--json")
    assert missing.returncode == 1, missing.stderr
    result = json.loads(missing.stdout)
    assert result["loaded"] and not result["completed"]
    assert result["ocrom"] == {
        "backed": False,
        "unbacked_reads": 1,
        "first_unbacked_address": 0xFFFF0020,
    }
    assert "unbacked OCROM" in result["error"]
    rom = tmp_path / "ocrom.bin"
    data = bytearray(65536)
    data[0x20:0x24] = bytes.fromhex("78563412")
    rom.write_bytes(data)
    backed = invoke(cli, "--sram", image, "3", "--ocrom", rom, "--json")
    assert backed.returncode == 0, backed.stderr
    result = json.loads(backed.stdout)
    assert result["ocrom"]["backed"] and not result["ocrom"]["unbacked_reads"]
    assert result["cpu"]["registers"][1] == 0x12345678
    assert rom.read_bytes() == data
    assert invoke(cli, "--rom", rom, "0", "--ocrom", rom).returncode == 2
    rom.write_bytes(b"short")
    invalid = invoke(cli, "--sram", image, "0", "--ocrom", rom, "--json")
    assert invalid.returncode == 1
    assert "65536" in json.loads(invalid.stdout)["error"]


@pytest.mark.parametrize("fill", [0x00, 0xFF])
def test_cli_rejects_blank_ocrom(cli: Path, tmp_path: Path, fill: int) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    rom = tmp_path / "blank.bin"
    rom.write_bytes(bytes([fill]) * 65536)
    result = invoke(cli, "--sram", image, "3", "--ocrom", rom, "--json")
    assert result.returncode == 1
    state = json.loads(result.stdout)
    assert not state["loaded"] and not state["ocrom"]["backed"]
    assert "OCROM input is blank" in state["error"]


def test_nand_ocrom_mmu_integration(cli: Path, tmp_path: Path) -> None:
    # Emulator-only fixture: synthetic NAND code sets up a DFLPT mapping to
    # a test word. No proprietary ROM content or device I/O is involved.
    code = bytes.fromhex(
        "40009fe540109fe5001080e53c309fe53c109fe5001083e538309fe58c3480e5"
        "34309fe5b020d3e1100f02ee0300a0e3100f03ee7900a0e3100f01ee1c009fe5"
        "001090e5feffffea00000c80120c000010c40180230100000110ffff12c3018024503412"
    )
    original = build_nand_boot_image(build_sb_image(code, 0x1000, 0x1000))
    nand = tmp_path / "fixture-nand.bin"
    nand.write_bytes(original)
    rom = tmp_path / "fixture-ocrom.bin"
    data = bytearray(65536)
    struct.pack_into("<I", data, 0x1114, 0xFFFF2FF2)
    struct.pack_into("<I", data, 0x2024, 0x12345678)
    rom.write_bytes(data)
    args = ("--nand", nand, "18", "--chip-id", "0x37b00002", "--json")
    absent = invoke(cli, *args)
    assert absent.returncode == 1
    state = json.loads(absent.stdout)
    assert state["loaded"] and not state["completed"]
    assert state["ocrom"]["first_unbacked_address"] == 0xFFFF1114
    assert state["cpu"]["registers"][2] == 0x37B0
    present = invoke(cli, *args, "--ocrom", rom)
    assert present.returncode == 0, present.stderr
    state = json.loads(present.stdout)
    assert state["completed"] and state["ocrom"]["backed"]
    assert not state["ocrom"]["unbacked_reads"]
    assert state["cpu"]["registers"][1] == 0x12345678
    assert state["cpu"]["registers"][2] == 0x37B0
    assert state["cpu"]["ttb"] == 0x800C0000
    assert state["cpu"]["exceptions"] == 0
    assert nand.read_bytes() == original
    assert rom.read_bytes() == data


def test_export_refuses_links_without_touching_target(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "loop.bin"
    image.write_bytes(bytes.fromhex("feffffea"))
    missing = tmp_path / "missing.pgm"
    alias = tmp_path / "alias.pgm"
    try:
        alias.symlink_to(missing)
    except (OSError, NotImplementedError):
        pytest.skip("Symbolic links unavailable")
    assert invoke(cli, "--sram", image, "1", "--frame", alias).returncode == 1
    assert alias.is_symlink() and not missing.exists()
    missing.write_bytes(b"keep me")
    assert invoke(cli, "--sram", image, "1", "--frame", alias).returncode == 1
    assert missing.read_bytes() == b"keep me"
    frame = tmp_path / "frame.pgm"
    assert invoke(cli, "--sram", image, "1", "--frame", frame).returncode == 0
    if os.name == "posix":
        assert frame.stat().st_mode & 0o077 == 0


def test_cli_portable_state_continuation(cli: Path, tmp_path: Path) -> None:
    image = tmp_path / "counter.bin"
    program = bytes.fromhex("0000a0e3010080e2fdffffea")
    image.write_bytes(program)
    statefile = tmp_path / "counter.aspstate"
    first = invoke(
        cli, "--sram", image, "101", "--usb", "50:on", "--save-state", statefile, "--json"
    )
    assert first.returncode == 0, first.stdout + first.stderr
    assert statefile.is_file()
    with statefile.open("rb") as f:
        header = f.read(152)
    assert header[:8] == b"ASPFILE1"
    assert header[72:80] == b"ASPSNAP\0"
    assert int.from_bytes(header[80:84], "little") == 2
    assert statefile.stat().st_size < 1024 * 1024  # no duplicate erased NAND
    resumed = invoke(cli, "--sram", image, "99", "--restore-state", statefile, "--json")
    direct = invoke(cli, "--sram", image, "200", "--usb", "50:on", "--json")
    assert resumed.returncode == direct.returncode == 0, resumed.stdout + resumed.stderr
    a, b = json.loads(resumed.stdout), json.loads(direct.stdout)
    assert a["completed_slots"] == 99
    for key in ("cpu", "activity", "virtual_time_ns", "serial", "ocrom", "frame_levels"):
        assert a[key] == b[key]
    assert image.read_bytes() == program
    assert invoke(cli, "--sram", image, "0", "--save-state", statefile).returncode == 1
    # Binding rejects a different launch input without starting it.
    image.write_bytes(bytes.fromhex("feffffea"))
    wrong = invoke(cli, "--sram", image, "0", "--restore-state", statefile, "--json")
    assert wrong.returncode == 1
    assert "does not match" in json.loads(wrong.stdout)["error"]
    image.write_bytes(program)
    # Corrupt a payload byte, not the launch identity or magic.
    with statefile.open("r+b") as f:
        f.seek(-1, 2)
        v = f.read(1)
        f.seek(-1, 2)
        f.write(bytes([v[0] ^ 1]))
    bad = invoke(cli, "--sram", image, "0", "--restore-state", statefile, "--json")
    assert bad.returncode == 1
    assert "corrupt or incompatible" in json.loads(bad.stdout)["error"]
    statefile.unlink()
