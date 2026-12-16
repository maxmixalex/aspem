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


def test_passive_system_inspector(program: Path, executable: Path, tmp_path: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        c.run(3)
        before = c.call("machine.status")
        cpu = c.call("debug.cpu")
        assert cpu["mode"] == "svc" and cpu["registers"] == before["cpu"]["registers"]
        assert {b["mode"] for b in cpu["banks"]} == {"usr", "fiq", "irq", "svc", "abt", "und"}
        assert cpu["cp15"]["control"] == before["cpu"]["control"] and cpu["tlb"] == []
        assert c.call("debug.translate", {"address": 0x80080000}) == {
            "address": 0x80080000,
            "mva": 0x80080000,
            "access": "read",
            "privilege": "privileged",
            "status": "ok",
            "source": "identity",
            "physical_address": 0x80080000,
            "fault_status": None,
            "table_address": None,
            "tlb_slot": None,
        }
        devices = c.call("debug.peripherals")
        assert len(devices) == 27 and len({d["base"] for d in devices}) == 27
        assert all(0 < d["field_count"] <= 64 for d in devices)
        first = tmp_path / "before.aspstate"
        second = tmp_path / "after.aspstate"
        c.call("snapshot.save", {"path": str(first)})
        for d in devices:
            fields = c.call("debug.peripheral", {"base": d["base"]})
            assert fields["name"] == d["name"] and len(fields["fields"]) == d["field_count"]
        usb = c.call("debug.peripheral", {"base": 0x80080000})["fields"]
        assert usb["CLOCK_GATED"] == 1 and usb["HOST_CONNECTED"] == 0
        for params in (
            {"address": -1},
            {"address": 0, "access": "execute"},
            {"address": 0, "privilege": "sys"},
        ):
            with pytest.raises(AgentError):
                c.call("debug.translate", params)
        with pytest.raises(AgentError):
            c.call("debug.peripheral", {"base": 0x1234})
        assert c.call("machine.status") == before
        c.call("snapshot.save", {"path": str(second)})
        assert first.read_bytes() == second.read_bytes()
        c.call("power.battery", {"adc": 1937})
        assert (
            c.call("debug.peripheral", {"base": 0x80050000})["fields"]["BATTERY_ADC_CODE"] == 1937
        )
        c.call("usb.connect")
        assert c.call("debug.peripheral", {"base": 0x80044000})["fields"]["VBUS_PRESENT"] == 1
        assert c.call("debug.peripheral", {"base": 0x80080000})["fields"]["HOST_CONNECTED"] == 1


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


def test_portable_snapshot_cross_frontend(program: Path, executable: Path, tmp_path: Path) -> None:
    state_file = tmp_path / "state with spaces.aspstate"
    with Calculator(program, executable=executable, kind="sram") as c:
        c.run(3)
        c.call("keyboard.down", {"key": "shift"})
        c.call("usb.connect")
        c.call("power.battery", {"adc": 2000})
        c.call("debug.breakpoint.add", {"address": 12})
        c.call("debug.trace.start", {"capacity": 8})
        checkpoint = c.call("checkpoint.create")
        start = c.call("machine.status")
        assert c.call("snapshot.save", {"path": str(state_file)}) == start
        with pytest.raises(AgentError, match="destination must not exist"):
            c.call("snapshot.save", {"path": str(state_file)})
        assert c.call("machine.status") == start
        c.call("keyboard.up", {"key": "shift"})
        c.call("usb.disconnect")
        c.call("power.battery", {"adc": 1111})
        c.call("machine.step")
        restored = c.call("snapshot.restore", {"path": str(state_file)})
        assert restored == {**start, "generation": start["generation"] + 1}
        assert c.call("checkpoint.list") == [checkpoint]
        assert c.call("debug.breakpoint.list") == [12]
        assert c.call("debug.trace.info")["active"] is False
        assert c.call("debug.trace.info")["count"] == 0
        assert c.call("keyboard.release_all")["keys_down"] == []
        current = c.call("machine.status")
        corrupt = tmp_path / "corrupt.aspstate"
        corrupt.write_bytes(b"ASPFILE1" + b"0" * 100)
        with pytest.raises(AgentError):
            c.call("snapshot.restore", {"path": str(corrupt)})
        assert c.call("machine.status") == current

    with Calculator(program, executable=executable, kind="sram", restore_state=state_file) as c:
        assert c.initial_state == start
        assert c.call("debug.breakpoint.list") == []
        assert c.call("checkpoint.list") == []
        resumed = c.run(7)["state"]
        assert c.call("keyboard.release_all")["keys_down"] == []
        assert c.call("usb.disconnect")["usb_connected"] is False

    # Continue the same guest image in the one-shot CLI, then load its
    # result in another Agent process without booting the guest again.
    cli_file = tmp_path / "from-cli.aspstate"
    subprocess.run(
        [
            str(executable),
            "--sram",
            str(program),
            "7",
            "--restore-state",
            str(state_file),
            "--save-state",
            str(cli_file),
            "--json",
        ],
        check=True,
        capture_output=True,
        text=True,
    )
    with Calculator(program, executable=executable, kind="sram", restore_state=cli_file) as c:
        assert c.initial_state["cpu"] == resumed["cpu"]
        assert c.initial_state["slots"] == resumed["slots"]
        assert c.initial_state["keys_down"] == ["shift"]
        assert c.initial_state["usb_connected"] is True
        assert c.initial_state["battery_adc"] == 2000

    # The public JSONL executable can also open the saved machine directly.
    env = {**os.environ, "PYTHONPATH": str(ROOT / "python")}
    p = subprocess.run(
        [
            sys.executable,
            "-m",
            "aspem_agent",
            "--exe",
            str(executable),
            "--sram",
            str(program),
            "--restore-state",
            str(state_file),
        ],
        input=b'{"id":1,"method":"machine.status"}\n',
        capture_output=True,
        env=env,
        timeout=30,
        check=True,
    )
    assert json.loads(p.stdout) == {"id": 1, "result": start}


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
        b'{"id":6,"method":"machine.run","params":{"slots":NaN}}',
        '{"id":7,"method":"machine.step"}'.encode("utf-16"),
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
    assert all("error" in r for r in replies[3:-1])
    assert replies[-1]["id"] == "last" and replies[-1]["result"]["slots"] == 3


def test_bounded_sequence_and_conditional_run(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        c.call("keyboard.down", {"key": "shift"})
        initial = c.call("machine.status")
        tap = {"key": "home", "hold_slots": 10, "settle_slots": 10}
        for taps in (
            [],
            [tap] * 33,
            [tap, {**tap, "key": "unknown"}],
            [tap, {**tap, "key": "shift"}],
            [tap, {**tap, "hold_slots": True}],
            [{**tap, "hold_slots": 50_000_000}],
            [tap, {"key": "2", "unknown": 0}],
            [tap, None],
        ):
            with pytest.raises(AgentError):
                c.call("keyboard.sequence", {"taps": taps})
            assert c.call("machine.status") == initial
        for params in (
            {"slots": 300, "condition": "unknown"},
            {"slots": 300, "condition": "display_changed", "poll_slots": 1},
            {"slots": 50_000_001, "condition": "powered_off"},
        ):
            with pytest.raises(AgentError):
                c.call("machine.run_until", params)
            assert c.call("machine.status") == initial
        c.call("debug.breakpoint.add", {"address": 8})
        result = c.call("keyboard.sequence", {"taps": [tap, tap]})
        assert result["reason"] == "breakpoint" and result["completed_slots"] == 2
        assert result["completed_taps"] == 0 and result["state"]["keys_down"] == ["shift"]
        result = c.call("machine.run_until", {"slots": 30, "condition": "display_changed"})
        assert result["reason"] == "breakpoint" and result["completed_slots"] == 0
        c.call("machine.step")
        c.call("debug.breakpoint.clear")
        result = c.call("keyboard.sequence", {"taps": [tap, tap]})
        assert result["completed_taps"] == 2 and result["completed_slots"] == 40
        assert result["state"]["keys_down"] == ["shift"]
        result = c.call("machine.run_until", {"slots": 123, "condition": "display_changed"})
        assert result["completed_slots"] == 123 and result["reason"] == "budget"
        assert (
            c.call("machine.run_until", {"slots": 0, "condition": "powered_off"})["completed_slots"]
            == 0
        )


def test_agent_output_refuses_existing_link(
    program: Path, executable: Path, tmp_path: Path
) -> None:
    missing = tmp_path / "missing.bin"
    alias = tmp_path / "alias.bin"
    try:
        alias.symlink_to(missing)
    except (OSError, NotImplementedError):
        pytest.skip("Symbolic links unavailable")
    with Calculator(program, executable=executable, kind="sram") as c:
        with pytest.raises(AgentError):
            c.call("storage.export_nand", {"path": str(alias)})
    assert alias.is_symlink() and not missing.exists()


def test_instruction_preview_is_readonly(program: Path, executable: Path, tmp_path: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        c.call("debug.breakpoint.add", {"address": 8})
        before = c.call("machine.status")
        view = c.call("debug.disassemble", {"count": 4})
        assert view["space"] == "virtual" and view["mode"] == "arm" and view["width"] == 4
        assert [r["mnemonic"] for r in view["rows"]] == [
            "mov r0, #0x7",
            "mov r1, #0x8",
            "mul r2, r0, r1",
            "b 0x0000000c",
        ]
        assert view["rows"][0]["pc"] and view["rows"][2]["breakpoint"]
        assert view["rows"][2]["physical_address"] == 8
        for address in (0x80080000, 0xFFFF0000):
            row = c.call(
                "debug.disassemble", {"address": address, "count": 1, "space": "physical"}
            )["rows"][0]
            assert row["opcode"] is None and row["mnemonic"] is None
        for params in (
            {"count": 129},
            {"mode": "bad"},
            {"space": "physical"},
            {"address": 2, "mode": "arm"},
            {"address": 0xFFFFFFFC, "count": 2},
        ):
            with pytest.raises(AgentError):
                c.call("debug.disassemble", params)
        assert c.call("machine.status") == before
    thumb = tmp_path / "thumb.bin"
    thumb.write_bytes(bytes.fromhex("07200831fee7ffff"))
    with Calculator(thumb, executable=executable, kind="sram") as c:
        view = c.call(
            "debug.disassemble", {"address": 0, "count": 4, "mode": "thumb", "space": "physical"}
        )
        assert view["width"] == 2
        assert [r["mnemonic"] for r in view["rows"]] == [
            "movs r0, #0x7",
            "adds r1, #0x8",
            "b 0x00000004",
            ".hword 0xffff",
        ]
        assert not any(r["pc"] or r["breakpoint"] for r in view["rows"])


def test_baseline_identity_binds_inputs_not_paths(
    program: Path, executable: Path, tmp_path: Path
) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        digest = c.call("machine.info")["baseline_sha256"]
        assert len(bytes.fromhex(digest)) == 32

        # Canonical length-prefixed fields, independent of native ABI/paths.
        def field(value: bytes) -> bytes:
            return struct.pack("<Q", len(value)) + value

        expected = (
            field(b"aspem.launch.v1")
            + struct.pack("<QQQ", 0, 0x37B00000, 0)
            + field(b"legacy")
            + field(b"normalized")
            + field(program.read_bytes())
            + field(b"")
            + field(b"")
        )
        assert digest == hashlib.sha256(expected).hexdigest()
        c.run(2)
        c.call("machine.restart")
        assert c.call("machine.info")["baseline_sha256"] == digest
    copied = tmp_path / "renamed.bin"
    copied.write_bytes(program.read_bytes())
    with Calculator(copied, executable=executable, kind="sram", chip_id=0x37B00000) as c:
        assert c.call("machine.info")["baseline_sha256"] == digest
    with Calculator(copied, executable=executable, kind="sram", chip_id=0x37B00002) as c:
        assert c.call("machine.info")["baseline_sha256"] != digest
    copied.write_bytes(bytes.fromhex("0900a0e3") + program.read_bytes()[4:])
    with Calculator(copied, executable=executable, kind="sram") as c:
        assert c.call("machine.info")["baseline_sha256"] != digest


def test_stock_storage_requires_normal_nand_session(
    program: Path, executable: Path, tmp_path: Path
) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        state = c.call("machine.status")
        for method, params in (
            ("storage.list", {}),
            ("storage.read_program", {"key": "06004100"}),
            ("storage.export_program", {"key": "06004100", "path": str(tmp_path / "program.txt")}),
            ("storage.import_program", {"name": "TEST", "path": str(tmp_path / "program.txt")}),
        ):
            with pytest.raises(AgentError, match="NAND boot"):
                c.call(method, params)
            assert c.call("machine.status") == state
        with pytest.raises(AgentError, match="identity"):
            c.call("storage.read_program", {"key": "not-a-key"})
        with pytest.raises(AgentError, match="name"):
            c.call(
                "storage.import_program",
                {"name": "bad name", "path": str(tmp_path / "program.txt")},
            )
        assert not (tmp_path / "program.txt").exists()
        assert c.call("machine.status") == state


def test_register_conditional_breakpoints(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "counter.bin"
    # MOV R0,#0; ADD R0,R0,#1; B 4.
    image.write_bytes(bytes.fromhex("0000a0e3010080e2fdffffea"))
    with Calculator(image, executable=executable, kind="sram") as c:
        assert "debug.breakpoint.details" in c.call("protocol.describe")["methods"]
        condition = {"register": "r0", "mask": 0xFF, "equals": 3}
        assert c.call("debug.breakpoint.add", {"address": 4, "condition": condition}) == [4]
        assert c.call("debug.breakpoint.details") == [{"address": 4, "condition": condition}]
        start = c.call("checkpoint.create")
        part = c.run(5)
        assert part["reason"] == "budget" and part["completed_slots"] == 5
        assert part["state"]["cpu"]["registers"][0] == 2
        hit = c.run(100)
        assert hit["reason"] == "breakpoint" and hit["completed_slots"] == 2
        assert hit["state"]["cpu"]["pc"] == 4
        assert hit["state"]["cpu"]["registers"][0] == 3
        assert c.run(100)["completed_slots"] == 0
        assert c.call("machine.step")["state"]["cpu"]["registers"][0] == 4
        assert c.run(7)["reason"] == "budget"
        c.call("debug.breakpoint.add", {"address": 4})
        assert c.call("debug.breakpoint.details") == [{"address": 4, "condition": None}]
        restored = c.call("checkpoint.restore", {"id": start["id"]})
        assert restored["slots"] == 0
        assert c.call("debug.breakpoint.details") == [{"address": 4, "condition": condition}]
        assert c.run(100)["completed_slots"] == 7
        assert c.call("debug.breakpoint.remove", {"address": 4}) == []
        assert c.call("debug.breakpoint.details") == []


def test_cpsr_breakpoint_and_invalid_conditions(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        before = c.call("machine.status")
        condition = {"register": "cpsr", "mask": 0x1F, "equals": before["cpu"]["cpsr"] & 0x1F}
        c.call("debug.breakpoint.add", {"address": 0, "condition": condition})
        for invalid in (
            None,
            {},
            {"register": "r16", "equals": 1},
            {"register": "r0", "equals": True},
            {"register": "r0", "mask": 0, "equals": 0},
            {"register": "r0", "mask": 1, "equals": 2},
            {"register": "r0", "equals": 1, "extra": 0},
        ):
            with pytest.raises(AgentError):
                c.call("debug.breakpoint.add", {"address": 0, "condition": invalid})
            assert c.call("debug.breakpoint.details") == [{"address": 0, "condition": condition}]
            assert c.call("machine.status") == before
        assert c.run(10)["completed_slots"] == 0
        c.call("debug.breakpoint.clear")
        assert c.call("debug.breakpoint.details") == []
        c.call("debug.breakpoint.add", {"address": 4, "condition": {"register": "r0", "equals": 7}})
        assert c.call("debug.breakpoint.details")[0]["condition"]["mask"] == 0xFFFFFFFF
        c.call("machine.restart")
        assert c.call("debug.breakpoint.details") == []


def test_data_watchpoints(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "data.bin"
    # MOV R0,#0x80; MOV R1,#42; STR R1,[R0]; LDR R2,[R0]; B .
    image.write_bytes(bytes.fromhex("8000a0e32a10a0e3001080e5002090e5feffffea"))
    with Calculator(image, executable=executable, kind="sram") as c:
        wp = {"address": 0x81, "length": 1, "access": "write", "space": "physical"}
        assert c.call("debug.watchpoint.add", wp) == [wp]
        saved = c.call("checkpoint.create")
        result = c.run(100)
        assert result["reason"] == "watchpoint" and result["completed_slots"] == 3
        assert result["state"]["cpu"]["pc"] == 12
        assert result["watchpoint"] == {
            "index": 0,
            "pc": 8,
            "virtual_address": 0x80,
            "physical_address": 0x80,
            "width": 4,
            "value": 42,
            "access": "write",
        }
        assert c.call("memory.read", {"address": 0x80, "count": 4})["hex"] == "2a000000"
        assert c.call("machine.status") == result["state"]
        read = {"address": 0x80, "length": 4, "access": "read", "space": "virtual"}
        assert c.call("debug.watchpoint.add", read) == [wp, read]
        hit = c.run(100)
        assert hit["reason"] == "watchpoint" and hit["completed_slots"] == 1
        assert hit["state"]["cpu"]["registers"][2] == 42
        assert hit["watchpoint"]["pc"] == 12 and hit["watchpoint"]["index"] == 1
        assert hit["watchpoint"]["access"] == "read"
        # Fetching the branch instruction must not trigger a CPU data watch.
        c.call("debug.watchpoint.add", {"address": 16, "length": 4, "access": "read"})
        assert c.run(5)["reason"] == "budget"
        c.call("checkpoint.restore", {"id": saved["id"]})
        assert c.call("debug.watchpoint.list") == [wp]
        assert c.run(2)["reason"] == "budget"
        # Explicit stepping ignores the watchpoint, without skipping the store.
        step = c.call("machine.step")
        assert step["reason"] == "budget" and "watchpoint" not in step
        assert step["state"]["cpu"]["pc"] == 12
        assert c.call("memory.read", {"address": 0x80, "count": 4})["hex"] == "2a000000"
        assert c.call("debug.watchpoint.remove", {"address": 0x81, "space": "physical"}) == []
        assert c.run(10)["reason"] == "budget"


def test_watchpoint_validation_and_conditional_run(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "data.bin"
    image.write_bytes(bytes.fromhex("8000a0e32a10a0e3001080e5002090e5feffffea"))
    with Calculator(image, executable=executable, kind="sram") as c:
        initial = c.call("machine.status")
        base = {"address": 0x80, "length": 4, "access": "read_write"}
        expected = {**base, "space": "virtual"}
        assert c.call("debug.watchpoint.add", base) == [expected]
        for invalid in (
            {**base, "length": 0},
            {**base, "length": True},
            {**base, "address": 0xFFFFFFFF},
            {**base, "access": "execute"},
            {**base, "space": "other"},
        ):
            with pytest.raises(AgentError):
                c.call("debug.watchpoint.add", invalid)
            assert c.call("machine.status") == initial
            assert c.call("debug.watchpoint.list") == [expected]
        c.call("debug.breakpoint.add", {"address": 8})
        bp = c.run(100)
        assert bp["reason"] == "breakpoint" and bp["completed_slots"] == 2
        c.call("debug.breakpoint.clear")
        result = c.call("machine.run_until", {"slots": 100, "condition": "display_changed"})
        assert result["reason"] == "watchpoint" and result["completed_slots"] == 1
        assert result["watchpoint"]["access"] == "write"
        # A tap stops at the watchpoint and releases the synthetic key.
        result = c.call("keyboard.tap", {"key": "home", "hold_slots": 10, "settle_slots": 10})
        assert result["reason"] == "watchpoint" and result["completed_slots"] == 1
        assert result["watchpoint"]["access"] == "read"
        assert result["state"]["keys_down"] == []
        assert c.call("debug.watchpoint.clear") == []
        c.call("debug.watchpoint.add", base)
        c.call("machine.restart")
        assert c.call("debug.watchpoint.list") == []


def test_trace_ring_and_stop_semantics(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        assert c.call("debug.trace.info") == {
            "active": False,
            "capacity": 0,
            "count": 0,
            "dropped": 0,
        }
        initial = c.call("machine.status")
        for params in ({"capacity": 0}, {"capacity": 1025}, {"capacity": True}):
            with pytest.raises(AgentError):
                c.call("debug.trace.start", params)
            assert c.call("machine.status") == initial
        c.call("debug.trace.start", {"capacity": 3})
        c.call("debug.breakpoint.add", {"address": 8})
        result = c.run(100)
        assert result["reason"] == "breakpoint" and result["completed_slots"] == 2
        first = c.call("debug.trace.read")
        assert [r["pc"] for r in first["rows"]] == [0, 4]
        assert [r["opcode"] for r in first["rows"]] == [0xE3A00007, 0xE3A01008]
        assert [r["next_pc"] for r in first["rows"]] == [4, 8]
        assert [r["slot"] for r in first["rows"]] == [0, 1]
        assert [r["time_ns"] for r in first["rows"]] == [0, 20]
        assert all(
            r["physical"] == r["pc"] and r["width"] == 4 and r["step_ok"] for r in first["rows"]
        )
        assert c.run(100)["completed_slots"] == 0
        assert c.call("debug.trace.read") == first
        c.call("machine.step")
        c.call("debug.breakpoint.clear")
        c.run(5)
        trace = c.call("debug.trace.read")
        assert trace["info"] == {"active": True, "capacity": 3, "count": 3, "dropped": 5}
        assert [r["slot"] for r in trace["rows"]] == [5, 6, 7]
        assert c.call("debug.trace.read", {"limit": 1})["rows"] == trace["rows"][-1:]
        after = c.call("machine.status")
        assert c.call("debug.trace.stop")["active"] is False
        assert c.call("machine.status") == after
        c.run(10)
        assert c.call("debug.trace.read")["rows"] == trace["rows"]
        c.call("debug.trace.clear")
        assert c.call("debug.trace.read")["rows"] == []


def test_trace_thumb_watchpoint_and_restore(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "thumbtrace.bin"
    image.write_bytes(bytes.fromhex("80202a210160fee7"))
    with Calculator(image, executable=executable, kind="sram", entry=1) as c:
        saved = c.call("checkpoint.create")
        c.call("debug.trace.start", {"capacity": 8})
        c.call("debug.watchpoint.add", {"address": 128, "length": 4, "access": "write"})
        result = c.run(100)
        assert result["reason"] == "watchpoint" and result["completed_slots"] == 3
        rows = c.call("debug.trace.read")["rows"]
        assert [row["pc"] for row in rows] == [0, 2, 4]
        assert [row["opcode"] for row in rows] == [0x2080, 0x212A, 0x6001]
        assert all(row["width"] == 2 and row["cpsr"] & 32 for row in rows)
        assert rows[-1]["next_pc"] == 6
        assert c.call("memory.read", {"address": 128, "count": 4})["hex"] == "2a000000"
        c.call("checkpoint.restore", {"id": saved["id"]})
        assert c.call("debug.trace.info") == {
            "active": False,
            "capacity": 8,
            "count": 0,
            "dropped": 0,
        }
        c.call("debug.trace.start", {"capacity": 2})
        c.run(3)
        assert c.call("debug.trace.info")["dropped"] == 1
        c.call("machine.restart")
        assert not c.call("debug.trace.info")["active"]
        assert c.call("debug.trace.read")["rows"] == []
        c.call("debug.trace.start", {"mode": "data"})
        c.run(3)
        (transfer,) = c.call("debug.trace.read")["rows"]
        assert transfer["thumb"] is True and transfer["pc"] == 4 and transfer["width"] == 4


def test_exception_and_mixed_trace(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "exception.bin"
    # MOV R0,#0x60000000; LDR R1,[R0] -> external data abort.
    image.write_bytes(bytes(32) + struct.pack("<II", 0xE3A00206, 0xE5901000))
    with Calculator(image, executable=executable, kind="sram", entry=32) as c:
        initial = c.call("machine.status")
        for mode in ("unknown", True, ["mixed"]):
            with pytest.raises(AgentError):
                c.call("debug.trace.start", {"mode": mode})
        assert c.call("machine.status") == initial
        c.call("debug.trace.start", {"capacity": 4, "mode": "mixed"})
        c.call("debug.breakpoint.add", {"address": 36})
        assert c.run(2)["completed_slots"] == 1
        assert [r["kind"] for r in c.call("debug.trace.read")["rows"]] == ["instruction"]
        c.call("machine.step")
        trace = c.call("debug.trace.read")
        assert trace["info"] == {
            "active": True,
            "capacity": 4,
            "count": 3,
            "dropped": 0,
            "mode": "mixed",
        }
        rows = trace["rows"]
        assert [r["kind"] for r in rows] == ["instruction", "instruction", "exception"]
        assert rows[-1]["exception"] == "data_abort"
        assert rows[-1]["slot"] == rows[-2]["slot"] == 1
        assert rows[-1]["pc"] == 36 and rows[-1]["vector"] == 16
        assert rows[-1]["link"] == 44 and rows[-1]["fault_address"] == 0x60000000
        assert rows[-1]["fault_status"] == 8
        assert rows[-1]["next_cpsr"] & 31 == 0x17
        c.call("machine.restart")
        c.call("debug.trace.start", {"capacity": 2, "mode": "exception"})
        c.run(2)
        assert c.call("debug.trace.read")["rows"] == [rows[-1]]


def test_data_trace_multitransfer_and_watchpoint(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "transfers.bin"
    # MOV R0,#128; MOV R1,#42; MOV R2,#3; STMIA R0,{R1,R2}; LDMIA R0,{R3,R4}; B .
    image.write_bytes(
        struct.pack("<6I", 0xE3A00080, 0xE3A0102A, 0xE3A02003, 0xE8800006, 0xE8900018, 0xEAFFFFFE)
    )
    with Calculator(image, executable=executable, kind="sram") as c:
        c.call("debug.trace.start", {"capacity": 3, "mode": "data"})
        c.call("debug.watchpoint.add", {"address": 128, "length": 4, "access": "write"})
        hit = c.run(12)
        assert hit["reason"] == "watchpoint" and hit["completed_slots"] == 4
        c.call("memory.read", {"address": 128, "count": 8})
        rows = c.call("debug.trace.read")["rows"]
        assert all(r["thumb"] is False for r in rows)
        assert [(r["pc"], r["slot"], r["access"], r["virtual"], r["value"]) for r in rows] == [
            (12, 3, "write", 128, 42),
            (12, 3, "write", 132, 3),
        ]
        assert c.run(5)["reason"] == "budget"
        result = c.call("debug.trace.read")
        assert result["info"]["dropped"] == 1
        assert result["rows"][0] == rows[1]
        assert [
            (r["access"], r["physical"], r["width"], r["value"]) for r in result["rows"][1:]
        ] == [("read", 128, 4, 42), ("read", 132, 4, 3)]
        c.call("machine.restart")
        c.call("debug.trace.start", {"mode": "data"})
        c.run(9)
        assert len(c.call("debug.trace.read")["rows"]) == 4


def test_advance_stops_between_chunks(
    program: Path, executable: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    with Calculator(program, executable=executable, kind="sram") as calc:
        calc.call("debug.breakpoint.add", {"address": 8})
        monkeypatch.setattr("aspem_agent.client.MAX_RUN_SLOTS", 1)
        assert calc.advance(0)["completed_slots"] == 0
        result = calc.advance(500_000_000)
        assert result["reason"] == "breakpoint"
        assert result["requested_slots"] == 500_000_000 and result["completed_slots"] == 2
        with pytest.raises(AgentError):
            calc.advance(-1)
        assert calc.call("machine.status")["slots"] == 2


def test_annunciators_and_home_validation(program: Path, executable: Path) -> None:
    with Calculator(program, executable=executable, kind="sram") as c:
        before = c.call("machine.status")
        status = c.call("display.annunciators")
        assert status["mask"] == status["bars"] == 0
        assert not any(status.values())
        assert c.call("program.inspect") == {
            "available": False,
            "globals": [],
            "frames": [],
            "source_utf16le": "",
        }
        assert c.call("program.until", {"statement": 2})["reason"] == "outside_debugger"
        for method, params in (
            ("program.run", {"name": "1X"}),
            ("program.until", {"statement": 0}),
            ("program.until", {"statement": 7, "max_steps": 129}),
            ("storage.read_object", {"key": "0A0z"}),
            ("storage.export_object", {"key": "0a", "path": "bad"}),
            ("program.debug", {"name": "ABC()"}),
            ("program.debug", {"name": "A\nenter"}),
            ("program.control", {"action": "f6"}),
            ("variable.store", {"name": "A", "value": True}),
            ("variable.store", {"name": "A", "value": 10**12}),
            ("variable.recall", {"name": "AZ"}),
            ("program.debug", {"name": "ABC"}),
        ):
            with pytest.raises(AgentError):
                c.call(method, params)
            assert c.call("machine.status") == before


def test_shared_sdk_workflow(program: Path, executable: Path, tmp_path: Path) -> None:
    with Calculator(program, kind="sram", executable=executable) as calc:
        assert calc.info()["machine"] == "hp39gii"
        assert calc.boot(2) == calc.status()
        assert calc.run(cycles=1)["cpu"]["registers"][2] == 56
        state = tmp_path / "state with spaces.aspstate"
        calc.save_state(state)
        assert calc.step()["slots"] == 4
        calc.load_state(state)
        assert calc.status()["slots"] == 3
        assert calc.capture().startswith(b"\x89PNG")
        assert len(calc.capture("raw")) == 32768
        assert calc.capture("pbm").startswith(b"P4\n256 128\n")
        assert calc.restart()["slots"] == 0
        for kwargs in ({}, {"slots": 1, "cycles": 2}, {"cycles": True}):
            with pytest.raises(AgentError):
                calc.call("machine.run", kwargs)
        assert calc.status()["slots"] == 0


def test_native_workbench_commands(program: Path, executable: Path, tmp_path: Path) -> None:
    command = [str(executable), "--sram", str(program)]

    def session(*args: str, lines: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [*command, *args], input=lines, cwd=tmp_path, text=True, capture_output=True, timeout=90
        )

    agent = session(
        "--agent-session",
        lines="capabilities\nwait 2\nbad\nstep-cycle\nmemory-read 0x0 4\nstatus\n",
    )
    assert agent.returncode == 0, agent.stderr
    rows = [json.loads(line) for line in agent.stdout.splitlines()]
    assert len(rows) == 6 and rows[0]["result"]["transport"] == 1
    assert not rows[2]["ok"] and rows[4]["result"]["hex"] == "0700a0e3"
    assert rows[-1]["result"]["slots"] == 3
    script = tmp_path / "script.txt"
    script.write_text(
        "# keep paths with spaces\nwait 2\nsnapshot-save saved machine.aspstate\nstep-cycle\nsnapshot-load saved machine.aspstate\nframe test.raw\nshot test.pbm\nstatus",
        encoding="utf8",
    )
    replay = session("--replay", str(script), lines="")
    assert replay.returncode == 0, replay.stdout
    assert json.loads(replay.stdout.splitlines()[-1])["slots"] == 2
    assert (tmp_path / "test.raw").stat().st_size == 32768
    assert (tmp_path / "test.pbm").read_bytes().startswith(b"P4\n256 128\n")
    fail = session("--replay", "-", lines="step-cycle\nshot test.pbm\nframe unexpected.raw\n")
    assert fail.returncode != 0 and "Replay line 2" in fail.stdout
    assert not (tmp_path / "unexpected.raw").exists()
    assert session("--cycles", "3", "--json", lines="").returncode == 0
    assert session("--cycles", "3", "--session", lines="").returncode != 0


def test_workbench_conditions_and_import_validation(program: Path, executable: Path) -> None:
    with Calculator(program, kind="sram", executable=executable) as calc:
        call = calc.call
        call("debug.breakpoint.add", {"address": 8})
        call("debug.breakpoint.condition.add", {"address": 4, "expression": "R0 & 0xFF == 7"})
        assert calc.run(10)["completed_slots"] == 1
        assert call("debug.breakpoint.condition.list")[0]["address"] == 4
        for expression in ("R0 == 0xFFFfFffff", "r16 == 1", "r0 == 7\nrun 20", "R1 & 0 == 0"):
            with pytest.raises(AgentError):
                call("debug.breakpoint.condition.add", {"address": 0, "expression": expression})
        assert call("debug.breakpoint.condition.clear") == []
        assert call("debug.breakpoint.list") == [8]
        before = calc.status()
        for paths in ([], ["f.txt", "F.txt"], ["123.txt"], ["a.txt"] * 17, ["A.txt"]):
            with pytest.raises(AgentError):
                call("storage.import", {"paths": paths})
        assert calc.status() == before


def test_arm_workbench_frozen_and_ports(executable: Path, tmp_path: Path) -> None:
    image = tmp_path / "frozen.bin"
    image.write_bytes(bytes.fromhex("8000a0e32a10a0e3001080e5002090e5feffffea"))
    with Calculator(image, executable=executable, kind="sram") as c:
        call = c.call
        ports = call("debug.port.list")
        assert len(ports) == 12
        dout = {"address": 0x80018400, "width": 4, "value": 1}
        changed = call("debug.port.write", dout)
        assert changed[0]["name"] == "DOUT0" and changed[0]["value"] == 1
        for p in (dout | {"address": 0x80018500}, dout | {"width": 1}):
            with pytest.raises(AgentError):
                call("debug.port.write", p)
        assert call("debug.port.list") == changed
        call("debug.freeze.set", {"target": "r1", "value": 23})
        call("debug.freeze.set", {"target": "M32@0x80", "value": 7})
        rules = call("debug.freeze.set", {"target": "M32@0x80080", "value": 9})
        assert len(rules) == 2
        for key in ("M8@129", "R15", "M32@0xffff0000", "M32@0x80018400", "M16@133", "R0\nrun 1"):
            with pytest.raises(AgentError):
                call("debug.freeze.set", {"target": key, "value": 0})
        assert call("debug.freeze.list") == rules
        call("debug.watchpoint.add", {"address": 0x80, "length": 1, "access": "write"})
        result = c.run(10)
        assert result["reason"] == "watchpoint" and result["watchpoint"]["value"] == 23
        assert call("memory.read", {"address": 0x80, "count": 4})["hex"] == "09000000"
        assert c.step()["cpu"]["registers"][2] == 9
        assert len(call("debug.freeze.remove", {"index": 0})) == 1
        c.restart()
        assert call("debug.freeze.list") == []


@pytest.mark.parametrize("thumb", [False, True])
def test_call_stack_capture(executable: Path, tmp_path: Path, thumb: bool) -> None:
    image = tmp_path / "calls.bin"
    # ARM BL + BX LR, or BX into Thumb, BL pair, BX LR.
    code = "0900a0e310ff2fe100f002f8fee700007047" if thumb else "000000ebfeffffea1eff2fe1"
    image.write_bytes(bytes.fromhex(code))
    with Calculator(image, executable=executable, kind="sram") as c:
        call = c.call
        call("debug.callstack.capture", {"enabled": True})
        call("debug.trace.start", {"capacity": 8, "mode": "data"})
        c.run(4 if thumb else 1)
        frames = call("debug.callstack.list")["frames"]
        assert len(frames) == 1 and frames[0]["thumb"] is thumb
        assert frames[0]["target"] == (16 if thumb else 8)
        assert frames[0]["return_address"] == (12 if thumb else 4)
        assert call("debug.trace.read")["rows"] == []
        c.step()
        assert call("debug.callstack.list")["frames"] == []
        call("debug.callstack.capture", {"enabled": False})
        assert not call("debug.callstack.clear")["enabled"]
