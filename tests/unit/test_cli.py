"""Native CLI process contracts; no proprietary firmware is needed."""

import json
import os
import subprocess
from pathlib import Path

import pytest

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
