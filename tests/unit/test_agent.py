"""Persistent agent protocol; the fixtures contain no original firmware."""

from __future__ import annotations

import base64
import hashlib
import json
import os
import struct
import subprocess
import sys
from pathlib import Path

import pytest
from aspem_agent import AgentError, Calculator

from build import BUILD, ROOT


@pytest.fixture
def program(tmp_path: Path) -> Path:
    path = tmp_path / "loop.bin"
    # MOV R0,#7; MOV R1,#8; MUL R2,R0,R1; B .
    path.write_bytes(bytes.fromhex("0700a0e30810a0e3900102e0feffffea"))
    return path


@pytest.fixture
def executable() -> Path:
    path = BUILD / ("aspem-cli.exe" if os.name == "nt" else "aspem-cli")
    if not path.is_file():
        pytest.skip("CLI has not been built")
    return path


def test_session_breakpoints_and_observation(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        assert c.call("protocol.describe")["max_run_slots"] == 50_000_000
        info = c.call("machine.info")
        assert info["machine"] == "hp39gii" and info["boot_kind"] == "sram"
        start = c.call("machine.status")
        assert start["slots"] == 0
        assert c.call("debug.breakpoint.add", {"address": 8}) == [8]
        r = c.run(100)
        assert r["reason"] == "breakpoint" and r["completed_slots"] == 2
        assert r["state"]["cpu"]["pc"] == 8
        assert c.run(100)["completed_slots"] == 0
        assert (
            c.call("memory.read", {"address": 0, "count": 16})["hex"] == program.read_bytes().hex()
        )
        assert (
            c.call("memory.read", {"address": 0x80000, "count": 16})["hex"]
            == program.read_bytes().hex()
        )
        for address in (0x80080000, 0xFFFF0000, 0xFFFFFFFE):
            with pytest.raises(AgentError):
                c.call("memory.read", {"address": address, "count": 4})
        assert c.call("machine.status") == r["state"]
        r = c.call("machine.step")
        assert r["completed_slots"] == 1 and r["state"]["cpu"]["registers"][2] == 56
        assert c.call("debug.breakpoint.remove", {"address": 8}) == []
        assert c.run(2)["state"]["slots"] == 5
        assert c.run(0)["completed_slots"] == 0


def test_checkpoint_branching_and_display_digest(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        assert c.call("checkpoint.list") == []
        c.call("keyboard.down", {"key": "shift"})
        c.call("debug.breakpoint.add", {"address": 12})
        c.call("power.battery", {"adc": 2000})
        c.call("usb.connect")
        start = c.call("machine.status")
        frame = c.call("display.capture", {"format": "raw"})
        digest = hashlib.sha256(base64.b64decode(frame["data"])).hexdigest()
        assert frame["sha256"] == digest
        assert c.call("display.digest")["sha256"] == digest
        assert c.call("machine.status") == start
        first = c.call("checkpoint.create")
        assert first == {"id": 1, "slots": start["slots"]}
        assert c.call("machine.status") == start
        progressed = c.run(100)["state"]
        second = c.call("checkpoint.create")
        assert c.call("checkpoint.list") == [first, second]
        with pytest.raises(AgentError, match="limit"):
            c.call("checkpoint.create")
        assert c.call("machine.status") == progressed
        restored = c.call("checkpoint.restore", {"id": first["id"]})
        assert restored["generation"] == start["generation"] + 1
        assert restored == {**start, "generation": restored["generation"]}
        assert c.call("debug.breakpoint.list") == [12]
        rerun = c.run(100)["state"]
        assert rerun == {**progressed, "generation": rerun["generation"]}
        c.call("keyboard.up", {"key": "shift"})
        c.call("usb.disconnect")
        c.call("debug.breakpoint.clear")
        state = c.call("machine.status")
        with pytest.raises(AgentError, match="Unknown checkpoint"):
            c.call("checkpoint.restore", {"id": 99})
        assert c.call("machine.status") == state
        recovered = c.call("checkpoint.restore", {"id": second["id"]})
        assert recovered == {**progressed, "generation": recovered["generation"]}
        assert c.call("debug.breakpoint.list") == [12]
        assert c.call("checkpoint.drop", {"id": first["id"]}) == {"dropped": first["id"]}
        assert c.call("checkpoint.list") == [second]
        c.call("checkpoint.drop", {"id": second["id"]})
        assert c.call("checkpoint.list") == []


def test_keyboard_capture_restart_and_nand(program: Path, executable: Path, tmp_path: Path) -> None:
    original = program.read_bytes()
    with Calculator(program, executable=executable, kind="sram") as c:
        keys = c.call("keyboard.keys")
        assert len(keys) == 51 and len({x["code"] for x in keys}) == 51
        c.call("keyboard.down", {"key": "SHIFT"})
        assert c.tap("home", 100, 20)["state"]["keys_down"] == ["shift"]
        c.call("keyboard.down", {"key": "2"})
        assert c.call("keyboard.release_all")["keys_down"] == []
        c.call("usb.connect")
        assert c.call("power.battery", {"adc": 2000})["battery_adc"] == 2000
        state = c.call("machine.status")
        raw = c.call("display.capture", {"format": "raw"})
        assert (raw["width"], raw["height"]) == (256, 128)
        pixels = base64.b64decode(raw["data"])
        assert len(pixels) == 32768
        png = base64.b64decode(c.call("display.capture")["data"])
        assert png[:8] == b"\x89PNG\r\n\x1a\n"
        assert struct.unpack_from(">II", png, 16) == (256, 128)
        pgm = base64.b64decode(c.call("display.capture", {"format": "pgm"})["data"])
        assert pgm == b"P5\n256 128\n255\n" + pixels
        assert c.call("machine.status") == state
        output = tmp_path / "NAND with space.bin"
        result = c.call("storage.export_nand", {"path": str(output)})
        assert output.stat().st_size == result["bytes"] == c.call("machine.info")["nand_bytes"]
        with pytest.raises(AgentError):
            c.call("storage.export_nand", {"path": str(output)})
        c.call("debug.breakpoint.add", {"address": 12})
        c.call("keyboard.down", {"key": "shift"})
        reboot = c.call("machine.restart")
        assert reboot["generation"] == 1 and reboot["slots"] == 0
        assert reboot["keys_down"] == [] and not reboot["usb_connected"]
        assert reboot["battery_adc"] is None and c.call("debug.breakpoint.list") == []
        assert c.run(3)["state"]["cpu"]["registers"][2] == 56
    assert program.read_bytes() == original


def test_validation_is_nonmutating(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        state = c.call("machine.status")
        for method, params in (
            ("machine.run", {"slots": True}),
            ("machine.run", {"slots": -1}),
            ("machine.run", {"slots": 50_000_001}),
            ("machine.run", {"slots": 1, "bogus": 0}),
            ("machine.step", {"slots": 1}),
            ("keyboard.tap", {"key": "home", "hold_slots": 0}),
            ("keyboard.tap", {"key": "home\nrun 999"}),
            ("keyboard.tap", {"key": "unknown"}),
            ("power.battery", {"adc": 4096}),
            ("debug.breakpoint.add", {"address": 1}),
            ("display.capture", {"format": "jpg"}),
            ("unknown.method", {}),
        ):
            with pytest.raises(AgentError):
                c.call(method, params)
            assert c.call("machine.status") == state


def test_fault_latches_and_restart_recovers(tmp_path: Path, executable: Path) -> None:
    # Unsupported CP15 operation in a synthetic SRAM fixture.
    image = tmp_path / "fault.bin"
    image.write_bytes(bytes.fromhex("100f00ee"))
    with Calculator(image, executable=executable, kind="sram") as c:
        with pytest.raises(AgentError) as e:
            c.run(5)
        assert e.value.code == "guest_fault"
        fault = c.call("machine.status")
        assert fault["fault"] is not None
        with pytest.raises(AgentError, match="latched"):
            c.call("keyboard.down", {"key": "2"})
        assert c.call("machine.status") == fault
        assert c.call("display.capture")["width"] == 256
        restart = c.call("machine.restart")
        assert restart["fault"] is None and restart["generation"] == 1


def test_jsonl_transport_ids_and_recovery(program: Path, executable: Path) -> None:
    env = {**os.environ, "PYTHONPATH": str(ROOT / "python")}
    requests = [
        b'{"id":"first","method":"protocol.describe"}',
        b'{"id":2,"method":"machine.run","params":{"slots":3}}',
        b'{"id":3,"method":"machine.run","params":{"slots":true}}',
        b'{"id":4,"method":"machine.run","params":{"slots":1,"slots":2}}',
        b'{"id":true,"method":"machine.step"}',
        b"[1,2]",
        b"{" + b" " * 33000,
        b'{"id":"last","method":"machine.status"}',
    ]
    p = subprocess.run(
        [sys.executable, "-m", "aspem_agent", "--exe", str(executable), "--sram", str(program)],
        input=b"\n".join(requests) + b"\n",
        capture_output=True,
        env=env,
        timeout=30,
        check=False,
    )
    assert p.returncode == 0, p.stderr
    replies = [json.loads(line) for line in p.stdout.splitlines()]
    assert len(replies) == len(requests)
    assert replies[0]["id"] == "first"
    assert replies[1]["id"] == 2 and replies[1]["result"]["state"]["cpu"]["registers"][2] == 56
    assert replies[2]["id"] == 3 and replies[2]["error"]["code"] == "invalid_params"
    assert all("error" in r for r in replies[3:7])
    assert replies[7]["id"] == "last" and replies[7]["result"]["slots"] == 3
