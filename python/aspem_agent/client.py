"""Local, synchronous agent transport. All guest state lives in aspem-cli."""

from __future__ import annotations

import base64
import contextlib
import hashlib
import json
import os
import queue
import re
import struct
import subprocess
import threading
import zlib
from pathlib import Path
from typing import Any, cast

MAX_RUN_SLOTS = 50_000_000
MAX_CYCLES = MAX_RUN_SLOTS
STOCK_BOOT_SLOTS = 1_020_000_000
MAX_REQUEST_BYTES = 32_768
MAX_NATIVE_BYTES = 8192
MAX_TAPS = 32
MAX_RESPONSE_CHARS = 262_144
DEFAULT_HOLD = 5_000_000
DEFAULT_SETTLE = 5_000_000


class AgentError(RuntimeError):
    def __init__(self, code: str, message: str, state: dict[str, Any] | None = None):
        super().__init__(message)
        self.code, self.state = code, state
        self.faulted = code == "guest_fault"


# This table is the public protocol contract, not an open-ended native command passthrough.
METHODS: dict[str, dict[str, Any]] = {
    "protocol.describe": {},
    "machine.info": {},
    "machine.status": {},
    "machine.run": {
        "slots?": "uint:0..50000000 (exactly one budget)",
        "cycles?": "alias for slots",
    },
    "machine.run_until": {
        "slots": "uint:0..50000000",
        "condition": "display_changed|powered_off",
        "poll_slots?": "uint:50000..50000000",
    },
    "machine.step": {},
    "machine.restart": {},
    "checkpoint.create": {},
    "checkpoint.list": {},
    "checkpoint.restore": {"id": "uint32"},
    "checkpoint.drop": {"id": "uint32"},
    "snapshot.save": {"path": "string"},
    "snapshot.restore": {"path": "string"},
    "snapshot.load": {"path": "string"},
    "keyboard.keys": {},
    "keyboard.down": {"key": "string"},
    "keyboard.up": {"key": "string"},
    "keyboard.tap": {"key": "string", "hold_slots?": "uint", "settle_slots?": "uint"},
    "keyboard.release_all": {},
    "keyboard.sequence": {"taps": "array:1..32 tap objects; total slots <= 50000000"},
    "display.capture": {"format?": "png|pgm|pbm|raw"},
    "display.digest": {},
    "display.annunciators": {},
    "program.inspect": {},
    "program.until": {"statement": "1..32767", "max_steps?": "1..128"},
    "program.run": {"name": "A-Z followed by 0..7 uppercase letters/digits"},
    "program.debug": {"name": "A-Z followed by 0..7 uppercase letters/digits"},
    "program.control": {"action": "over|step|variables|stop|contents"},
    "variable.store": {"name": "A-Z", "value": "signed integer, up to 12 digits"},
    "variable.recall": {"name": "A-Z"},
    "memory.read": {"address": "uint32", "count": "uint:1..4096"},
    "debug.cpu": {},
    "debug.translate": {
        "address": "uint32",
        "access?": "read|write|fetch",
        "privilege?": "current|user|privileged",
    },
    "debug.peripherals": {},
    "debug.peripheral": {"base": "uint32"},
    "debug.disassemble": {
        "address?": "uint32 (default PC)",
        "count?": "uint:1..128",
        "mode?": "auto|arm|thumb",
        "space?": "virtual|physical",
    },
    "debug.breakpoint.add": {"address": "aligned uint32", "condition?": "register equality object"},
    "debug.breakpoint.remove": {"address": "aligned uint32"},
    "debug.breakpoint.list": {},
    "debug.breakpoint.details": {},
    "debug.freeze.set": {"target": "string", "value": "uint32"},
    "debug.freeze.list": {},
    "debug.freeze.clear": {},
    "debug.freeze.remove": {"index": "uint:0..127"},
    "debug.port.list": {},
    "debug.port.write": {"address": "uint32", "width": "4", "value": "uint32"},
    "debug.callstack.capture": {"enabled": "boolean"},
    "debug.callstack.list": {},
    "debug.callstack.clear": {},
    "debug.breakpoint.condition.add": {
        "address": "uint32",
        "expression": "R0..R15 or CPSR, optional & mask, == value",
    },
    "debug.breakpoint.condition.remove": {"address": "uint32"},
    "debug.breakpoint.condition.list": {},
    "debug.breakpoint.condition.clear": {},
    "debug.breakpoint.clear": {},
    "debug.watchpoint.add": {
        "address": "uint32",
        "length": "uint32 > 0",
        "access": "read|write|read_write",
        "space?": "virtual|physical",
    },
    "debug.watchpoint.remove": {"address": "uint32", "space?": "virtual|physical"},
    "debug.watchpoint.list": {},
    "debug.watchpoint.clear": {},
    "debug.trace.start": {"capacity?": "uint:1..1024", "mode?": "instruction|exception|mixed|data"},
    "debug.trace.stop": {},
    "debug.trace.clear": {},
    "debug.trace.info": {},
    "debug.trace.read": {"limit?": "uint:1..512"},
    "usb.connect": {},
    "usb.disconnect": {},
    "power.battery": {"adc": "uint:0..4095"},
    "storage.export": {"guest_path": "object key from storage.list", "path": "string"},
    "storage.import": {"paths": "1..16 new UTF-16LE Program sources, named by file stem"},
    "storage.export_nand": {"path": "string"},
    "storage.list": {},
    "storage.read_object": {"key": "identity from storage.list"},
    "storage.export_object": {"key": "identity from storage.list", "path": "string"},
    "storage.read_program": {"key": "Program identity from storage.list"},
    "storage.export_program": {"key": "Program identity from storage.list", "path": "string"},
    "storage.import_program": {
        "name": "1..8 uppercase ASCII letters/digits",
        "path": "UTF-16LE source file",
    },
}

NO_ARGS = {
    "program.inspect": "inspect-hp",
    "display.annunciators": "annunciators",
    "machine.info": "info",
    "machine.status": "status",
    "debug.freeze.list": "freeze-list",
    "debug.freeze.clear": "freeze-clear",
    "debug.port.list": "port-list",
    "debug.callstack.list": "call-stack-list",
    "debug.callstack.clear": "call-stack-clear",
    "debug.cpu": "inspect-cpu",
    "debug.peripherals": "devices",
    "machine.step": "step",
    "machine.restart": "restart",
    "checkpoint.create": "checkpoint-create",
    "checkpoint.list": "checkpoint-list",
    "keyboard.keys": "keys",
    "keyboard.release_all": "release-all",
    "debug.breakpoint.list": "breakpoints",
    "debug.breakpoint.details": "bp-details",
    "debug.breakpoint.clear": "bp-clear",
    "debug.watchpoint.list": "wp-list",
    "debug.watchpoint.clear": "wp-clear",
    "debug.trace.stop": "trace-stop",
    "debug.trace.clear": "trace-clear",
    "debug.trace.info": "trace-info",
    "usb.connect": "usb on",
    "usb.disconnect": "usb off",
}


def _uint(value: object, maximum: int, minimum: int = 0) -> int:
    if type(value) is not int or not minimum <= value <= maximum:
        raise AgentError("invalid_params", f"Expected an integer in {minimum}..{maximum}")
    return value


def _text(value: object) -> str:
    if not isinstance(value, str) or not value or "\x00" in value:
        raise AgentError("invalid_params", "Expected a nonempty string without NUL")
    return value


def _key(value: object) -> str:
    key = _text(value).lower()
    if key in {"exe", "return"}:
        key = "enter"
    elif key in {"on/c", "on_c"}:
        key = "on"
    if not key.isascii() or any(c.isspace() for c in key):
        raise AgentError("invalid_params", "Invalid key name")
    return key


def _tap(params: dict[str, Any]) -> tuple[str, int, int]:
    if not {"key"} <= params.keys() <= {"key", "hold_slots", "settle_slots"}:
        raise AgentError("invalid_params", "Invalid tap parameters")
    key = _key(params["key"])
    hold = _uint(params.get("hold_slots", DEFAULT_HOLD), MAX_RUN_SLOTS, 1)
    settle = _uint(params.get("settle_slots", DEFAULT_SETTLE), MAX_RUN_SLOTS)
    if hold + settle > MAX_RUN_SLOTS:
        raise AgentError("invalid_params", "Tap budget exceeds maximum run slots")
    return key, hold, settle


def _png(width: int, height: int, pixels: bytes) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return (
            struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        )

    scan = b"".join(b"\0" + pixels[y * width : (y + 1) * width] for y in range(height))
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 0, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(scan))
        + chunk(b"IEND", b"")
    )


class Calculator:
    """Own one persistent virtual HP 39gII child. No device I/O or network service."""

    def __init__(
        self,
        image: str | Path,
        *,
        executable: str | Path = "aspem-cli",
        kind: str = "nand",
        ocrom: str | Path | None = None,
        nand_image: str | Path | None = None,
        nand_profile: str = "legacy",
        nand_format: str = "normalized",
        chip_id: int | None = None,
        entry: int | None = None,
        restore_state: str | Path | None = None,
        timeout: float = 30.0,
    ):
        if kind not in {"nand", "sram", "rom", "sb"}:
            raise ValueError("Unknown boot image kind")
        if not 0 < timeout <= 300:
            raise ValueError("Timeout must be in (0, 300] seconds")
        self.timeout = timeout
        self._lock = threading.RLock()
        self._responses: queue.Queue[str | None] = queue.Queue()
        self._closed = False
        command = [os.fspath(executable), "--" + kind, os.fspath(image), "0", "--session"]
        command += ["--nand-profile", nand_profile, "--nand-format", nand_format]
        if ocrom is not None:
            command += ["--ocrom", os.fspath(ocrom)]
        if nand_image is not None:
            command += ["--nand-image", os.fspath(nand_image)]
        if chip_id is not None:
            command += ["--chip-id", str(_uint(chip_id, 0xFFFFFFFF))]
        if entry is not None:
            command += ["--entry", str(_uint(entry, 0xFFFFFFFF))]
        if restore_state is not None:
            command += ["--restore-state", os.fspath(restore_state)]
        # Inherit stderr: native diagnostic output is never part of the protocol,
        # nor can it fill an unread stderr pipe and deadlock a running child.
        self._process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, encoding="utf-8"
        )
        self._reader = threading.Thread(target=self._read_lines, daemon=True)
        self._reader.start()
        try:
            ready = self._receive()
            if not isinstance(ready, dict) or ready.get("protocol") != 1:
                raise AgentError("protocol_error", "Incompatible native session greeting")
            self.initial_state = ready["state"]
        except BaseException:
            self.close()
            raise

    def _read_lines(self) -> None:
        try:
            assert self._process.stdout is not None
            while line := self._process.stdout.readline(MAX_RESPONSE_CHARS + 1):
                if len(line) > MAX_RESPONSE_CHARS or not line.endswith("\n"):
                    self._responses.put(None)
                    return
                self._responses.put(line)
        finally:
            self._responses.put(None)

    def _receive(self) -> Any:
        try:
            line = self._responses.get(timeout=self.timeout)
        except queue.Empty as exc:
            self._terminate()
            raise AgentError(
                "timeout", "Native response deadline exceeded; session closed"
            ) from exc
        if line is None:
            self._terminate()
            raise AgentError("child_exit", "Native session exited")
        try:
            response = json.loads(line)
            if not isinstance(response, dict) or type(response.get("ok")) is not bool:
                raise ValueError("Invalid response envelope")
            if response["ok"]:
                return response["result"]
            error = response["error"]
            raise AgentError(error["code"], error["message"], error.get("state"))
        except (KeyError, TypeError, ValueError) as exc:
            self._terminate()
            raise AgentError("protocol_error", "Malformed native response; session closed") from exc

    def _terminate(self) -> None:
        self._closed = True
        if self._process.poll() is None:
            self._process.kill()
        self._process.wait()

    def _native(self, command: str) -> Any:
        with self._lock:
            if self._closed:
                raise AgentError("session_closed", "Native session is closed")
            if (
                len(command.encode("utf-8")) > MAX_NATIVE_BYTES
                or "\n" in command
                or "\r" in command
            ):
                raise AgentError("invalid_params", "Native command exceeds transport limits")
            try:
                assert self._process.stdin is not None
                self._process.stdin.write(command + "\n")
                self._process.stdin.flush()
            except (BrokenPipeError, OSError) as exc:
                self._terminate()
                raise AgentError("child_exit", "Native session pipe closed") from exc
            return self._receive()

    def call(self, method: str, params: dict[str, Any] | None = None) -> Any:
        """Validate the full request before any native mutation."""
        if params is None:
            params = {}
        if not isinstance(method, str) or method not in METHODS:
            raise AgentError("method_not_found", "Unknown agent method")
        if not isinstance(params, dict):
            raise AgentError("invalid_params", "Params must be an object")
        spec = METHODS[method]
        required = {key for key in spec if not key.endswith("?")}
        allowed = {key.removesuffix("?") for key in spec}
        if not required <= params.keys() <= allowed:
            raise AgentError("invalid_params", "Unknown or missing parameter")
        if method == "protocol.describe":
            return {
                "schema": "aspem.agent.v1",
                "version": 1,
                "transport": "jsonl",
                "methods": sorted(METHODS),
                "parameters": {name: spec.copy() for name, spec in METHODS.items()},
                "max_run_slots": MAX_RUN_SLOTS,
                "max_cycles": MAX_CYCLES,
                "max_checkpoints": 2,
                "max_taps": MAX_TAPS,
                "max_response_chars": MAX_RESPONSE_CHARS,
                "max_request_bytes": MAX_REQUEST_BYTES,
                "max_native_bytes": MAX_NATIVE_BYTES,
                "slot_ns": 20,
            }
        if method == "snapshot.load":
            method = "snapshot.restore"
        if method in NO_ARGS:
            return self._native(NO_ARGS[method])
        if method == "machine.run":
            if len(params) != 1:
                raise AgentError("invalid_params", "Supply exactly one of slots or cycles")
            if "cycles" in params:
                return self._native(f"run {_uint(params['cycles'], MAX_RUN_SLOTS)}")["state"]
            return self._native(f"run {_uint(params['slots'], MAX_RUN_SLOTS)}")
        if method == "machine.run_until":
            condition = params["condition"]
            if condition not in ("display_changed", "powered_off"):
                raise AgentError("invalid_params", "Unknown run condition")
            budget = _uint(params["slots"], MAX_RUN_SLOTS)
            poll = _uint(params.get("poll_slots", 1_000_000), MAX_RUN_SLOTS, 50000)
            return self._native(f"run-until {condition} {budget} {poll}")
        if method in {"keyboard.down", "keyboard.up"}:
            return self._native(f"{method.split('.')[-1]} {_key(params['key'])}")
        if method == "program.until":
            statement = _uint(params["statement"], 32767, 1)
            limit = _uint(params.get("max_steps", 32), 128, 1)
            with self._lock:
                original = None
                for steps in range(limit + 1):
                    view = self.call("program.inspect")
                    frames = view["frames"]
                    if not frames:
                        reason = "outside_debugger"
                    elif original is not None and original != frames[-1]["function"]:
                        reason = "function_changed"
                    elif frames[-1]["statement"] == statement:
                        reason = "statement"
                    elif steps == limit:
                        reason = "limit"
                    else:
                        original = frames[-1]["function"]
                        tap = self.call("program.control", {"action": "step"})
                        if tap["reason"] != "budget":
                            return {
                                "reason": tap["reason"],
                                "steps": steps,
                                "view": self.call("program.inspect"),
                            }
                        continue
                    return {"reason": reason, "steps": steps, "view": view}
        if method.startswith(("program.", "variable.")):
            action = method.split(".")[1]
            if action == "control":
                action = params["action"]
                if action not in ("over", "step", "variables", "stop", "contents"):
                    raise AgentError("invalid_params", "Unknown debugger softkey")
                command = f"home-plan {action}"
            else:
                name = params["name"]
                pattern = r"[A-Z]" if method.startswith("variable.") else r"[A-Z][A-Z0-9]{0,7}"
                if not isinstance(name, str) or not re.fullmatch(pattern, name):
                    raise AgentError("invalid_params", "Invalid HOME name")
                command = f"home-plan {action} {name}"
                if action == "store":
                    value = params["value"]
                    if type(value) is not int or abs(value) >= 10**12:
                        raise AgentError(
                            "invalid_params", "Expected a signed integer up to 12 digits"
                        )
                    command += f" {value}"
            # Hold the stream lock throughout entry, with a separate bounded
            # response per tap. Stop before the next key on any CPU debug hit.
            with self._lock:
                plan = self._native(command)
                completed = 0
                slots = 0
                for key in plan["keys"]:
                    result = self.tap(key, plan["hold"], plan["settle"])
                    slots += result["completed_slots"]
                    if result["reason"] != "budget":
                        break
                    completed += 1
                if completed == len(plan["keys"]):
                    result = self.run(25_000_000)
                    slots += result["completed_slots"]
                return {
                    "reason": result["reason"],
                    "completed_keys": completed,
                    "requested_keys": len(plan["keys"]),
                    "completed_slots": slots,
                    "state": result["state"],
                }
        if method == "keyboard.tap":
            key, hold, settle = _tap(params)
            return self._native(f"tap {key} {hold} {settle}")
        if method == "keyboard.sequence":
            taps = params["taps"]
            if not isinstance(taps, list) or not 1 <= len(taps) <= MAX_TAPS:
                raise AgentError("invalid_params", "Invalid tap sequence length")
            parts = []
            total = 0
            for item in taps:
                if not isinstance(item, dict):
                    raise AgentError("invalid_params", "Tap must be an object")
                key, hold, settle = _tap(item)
                total += hold + settle
                if total > MAX_RUN_SLOTS:
                    raise AgentError("invalid_params", "Sequence budget exceeds maximum run slots")
                parts.append(f"{key} {hold} {settle}")
            return self._native("sequence " + " ".join(parts))
        if method in {"checkpoint.restore", "checkpoint.drop"}:
            return self._native(
                f"checkpoint-{method.split('.')[-1]} {_uint(params['id'], 0xFFFFFFFF, 1)}"
            )
        if method in {"display.capture", "display.digest"}:
            fmt = params.get("format", "png")
            if fmt not in ("png", "pgm", "pbm", "raw"):
                raise AgentError("invalid_params", "Display format must be png, pgm, pbm or raw")
            frame = self._native("frame")
            width, height = frame["width"], frame["height"]
            if type(width) is not int or type(height) is not int or (width, height) != (256, 128):
                raise AgentError("protocol_error", "Unexpected display dimensions")
            if not isinstance(frame["data"], str) or len(frame["data"]) != width * height * 2:
                raise AgentError("protocol_error", "Unexpected display encoding")
            pixels = bytes.fromhex(frame["data"])
            if len(pixels) != width * height:
                raise AgentError("protocol_error", "Unexpected display extent")
            digest = hashlib.sha256(pixels).hexdigest()
            if method == "display.digest":
                return {"width": width, "height": height, "sha256": digest}
            if fmt == "png":
                pixels = _png(width, height, pixels)
            elif fmt == "pbm":
                # Netpbm P4: black is one, most significant bit first.
                packed = bytearray(len(pixels) // 8)
                for i, gray in enumerate(pixels):
                    if gray < 128:
                        packed[i // 8] |= 128 >> (i % 8)
                pixels = f"P4\n{width} {height}\n".encode() + packed
            elif fmt == "pgm":
                pixels = f"P5\n{width} {height}\n255\n".encode() + pixels
            return {
                "width": width,
                "height": height,
                "format": fmt,
                "sha256": digest,
                "encoding": "base64",
                "data": base64.b64encode(pixels).decode("ascii"),
            }
        if method == "debug.freeze.set":
            target = _text(params["target"])
            if not re.fullmatch(
                r"(?:[Rr][0-9]{1,2}|[Mm](?:8|16|32)@(?:0[xX][0-9a-fA-F]{1,8}|[0-9]{1,10}))", target
            ):
                raise AgentError("invalid_params", "Expected a register or physical RAM target")
            return self._native(f"freeze-set {target} {_uint(params['value'], 0xFFFFFFFF)}")
        if method == "debug.freeze.remove":
            return self._native(f"freeze-remove {_uint(params['index'], 127)}")
        if method == "debug.port.write":
            addr = _uint(params["address"], 0xFFFFFFFF)
            _uint(params["width"], 4, 4)
            return self._native(f"port-write {addr} 4 {_uint(params['value'], 0xFFFFFFFF)}")
        if method == "debug.callstack.capture":
            if not isinstance(params["enabled"], bool):
                raise AgentError("invalid_params", "Expected enabled flag")
            return self._native("call-stack-capture " + ("on" if params["enabled"] else "off"))
        if method == "debug.translate":
            address = _uint(params["address"], 0xFFFFFFFF)
            access, privilege = params.get("access", "read"), params.get("privilege", "current")
            if access not in ("read", "write", "fetch") or privilege not in (
                "current",
                "user",
                "privileged",
            ):
                raise AgentError("invalid_params", "Unknown translation access or privilege")
            return self._native(f"translate {address} {access} {privilege}")
        if method == "debug.peripheral":
            return self._native(f"device-fields {_uint(params['base'], 0xFFFFFFFF)}")
        if method == "debug.disassemble":
            mode, space = params.get("mode", "auto"), params.get("space", "virtual")
            if mode not in ("auto", "arm", "thumb") or space not in ("virtual", "physical"):
                raise AgentError("invalid_params", "Unknown instruction mode or address space")
            if space == "physical" and "address" not in params:
                raise AgentError("invalid_params", "Physical instruction view requires an address")
            target = str(_uint(params["address"], 0xFFFFFFFF)) if "address" in params else "pc"
            count = _uint(params.get("count", 16), 128, 1)
            return self._native(f"disassemble {target} {count} {mode} {space}")
        if method == "memory.read":
            address = _uint(params["address"], 0xFFFFFFFF)
            count = _uint(params["count"], 4096, 1)
            if address + count > 0x100000000:
                raise AgentError("invalid_params", "Memory range wraps the address space")
            return self._native(f"peek {address} {count}")
        if method.startswith("debug.breakpoint.condition."):
            with self._lock:
                return self._conditions(method.rsplit(".", 1)[1], params)
        if method in {"debug.breakpoint.add", "debug.breakpoint.remove"}:
            address = _uint(params["address"], 0xFFFFFFFF)
            if address & 1:
                raise AgentError("invalid_params", "Breakpoint address must be halfword aligned")
            if method == "debug.breakpoint.add" and "condition" in params:
                condition = params["condition"]
                if not isinstance(condition, dict) or not (
                    {"register", "equals"} <= condition.keys() <= {"register", "equals", "mask"}
                ):
                    raise AgentError(
                        "invalid_params", "Expected register, equals and optional mask"
                    )
                registers = [f"r{i}" for i in range(16)] + ["cpsr"]
                register = condition["register"]
                if not isinstance(register, str) or register not in registers:
                    raise AgentError("invalid_params", "Unknown condition register")
                mask = _uint(condition.get("mask", 0xFFFFFFFF), 0xFFFFFFFF, 1)
                value = _uint(condition["equals"], 0xFFFFFFFF)
                if value & ~mask:
                    raise AgentError("invalid_params", "Condition equals contains unmasked bits")
                return self._native(
                    f"bp-add-if {address} {registers.index(register)} {mask} {value}"
                )
            op = "bp-add" if method.endswith(".add") else "bp-remove"
            return self._native(f"{op} {address}")
        if method in {"debug.watchpoint.add", "debug.watchpoint.remove"}:
            address = _uint(params["address"], 0xFFFFFFFF)
            space = params.get("space", "virtual")
            if space not in ("virtual", "physical"):
                raise AgentError("invalid_params", "Unknown watchpoint address space")
            if method.endswith(".remove"):
                return self._native(f"wp-remove {address} {space}")
            length = _uint(params["length"], 0xFFFFFFFF, 1)
            access = params["access"]
            if address + length > 0x100000000 or access not in ("read", "write", "read_write"):
                raise AgentError("invalid_params", "Invalid watchpoint range or access")
            return self._native(f"wp-add {address} {space} {length} {access}")
        if method == "debug.trace.start":
            mode = params.get("mode", "instruction")
            if mode not in ("instruction", "exception", "mixed", "data"):
                raise AgentError("invalid_params", "Unknown trace mode")
            return self._native(
                f"trace-start {_uint(params.get('capacity', 1024), 1024, 1)} {mode}"
            )
        if method == "debug.trace.read":
            return self._native(f"trace-read {_uint(params.get('limit', 128), 512, 1)}")
        if method == "power.battery":
            return self._native(f"battery {_uint(params['adc'], 4095)}")
        if method == "storage.list":
            catalog = self._native("storage-list")
            for item in catalog["entries"]:
                item["name"] = bytes.fromhex(item["key"][4:]).decode("utf-16-le", errors="replace")
            return catalog
        if method == "storage.export":
            return self.call(
                "storage.export_object", {"key": params["guest_path"], "path": params["path"]}
            )
        if method == "storage.import":
            paths = params["paths"]
            if not isinstance(paths, list) or not 1 <= len(paths) <= 16:
                raise AgentError("invalid_params", "Expected 1..16 Program sources")
            names = set()
            batch = ["program-import-batch"]
            for source in paths:
                file = Path(_text(source))
                if not re.fullmatch(r"[a-zA-Z][a-zA-Z0-9]{0,7}", file.stem):
                    raise AgentError("invalid_params", "Invalid Program file stem")
                name = file.stem.upper()
                if name in names:
                    raise AgentError("invalid_params", "Duplicate Program name")
                names.add(name)
                try:
                    encoded = str(file.absolute()).encode("utf-8").hex()
                except UnicodeError as exc:
                    raise AgentError("invalid_params", "Invalid UTF-8 input path") from exc
                batch.extend((name, encoded))
            return self._native(" ".join(batch))
        if method == "storage.import_program":
            name = _text(params["name"])
            if (
                not 1 <= len(name) <= 8
                or not "A" <= name[0] <= "Z"
                or any(ch not in "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789" for ch in name)
            ):
                raise AgentError("invalid_params", "Invalid stock Program name")
            path = _text(params["path"])
            try:
                encoded = str(Path(path).absolute()).encode("utf-8").hex()
            except UnicodeError as exc:
                raise AgentError("invalid_params", "Invalid UTF-8 input path") from exc
            return self._native(f"program-import {name} {encoded}")
        if method in {
            "storage.read_program",
            "storage.export_program",
            "storage.read_object",
            "storage.export_object",
        }:
            kind = "object" if method.endswith("_object") else "program"
            key = _text(params["key"])
            if (
                not 4 <= len(key) <= 512
                or len(key) % 4
                or (kind == "program" and not key.startswith("06"))
                or any(ch not in "0123456789abcdef" for ch in key)
            ):
                raise AgentError("invalid_params", "Invalid stock object identity")
            if method.startswith("storage.read_"):
                return self._native(f"{kind}-read {key}")
            path = _text(params["path"])
            try:
                encoded = str(Path(path).absolute()).encode("utf-8").hex()
            except UnicodeError as exc:
                raise AgentError("invalid_params", "Invalid UTF-8 output path") from exc
            return self._native(f"{kind}-export {key} {encoded}")
        if method in {"storage.export_nand", "snapshot.save", "snapshot.restore"}:
            path = _text(params["path"])
            try:
                encoded = str(Path(path).absolute()).encode("utf-8").hex()
            except UnicodeError as exc:
                raise AgentError("invalid_params", "Invalid UTF-8 file path") from exc
            command = {
                "storage.export_nand": "nand-export",
                "snapshot.save": "snapshot-save",
                "snapshot.restore": "snapshot-restore",
            }[method]
            return self._native(f"{command} {encoded}")
        raise AssertionError("Method table and dispatcher disagree")

    def _conditions(self, operation: str, params: dict[str, Any]) -> list[dict[str, Any]]:
        """Keep ordinary stops intact when managing the conditional subset."""
        address = _uint(params["address"], 0xFFFFFFFF) if "address" in params else None
        if address is not None and address & 1:
            raise AgentError("invalid_params", "Breakpoint address must be halfword aligned")
        rows = self._native("bp-details")
        if operation == "add":
            text = _text(params["expression"])
            integer = r"(0x[0-9a-f]{1,8}|[0-9]{1,10})"
            match = re.fullmatch(
                rf" *(r[0-9]{{1,2}}|cpsr) *(?:& *{integer} *)?== *{integer} *",
                text,
                re.IGNORECASE | re.ASCII,
            )
            if len(text) > 160 or not match:
                raise AgentError("invalid_params", "Expected register [& mask] == value")
            if any(r["address"] == address and r["condition"] is None for r in rows):
                raise AgentError("invalid_params", "An ordinary breakpoint occupies that address")
            register, mask, value = match.groups()

            def number(token: str) -> int:
                return int(token, 16 if token.lower().startswith("0x") else 10)

            self.call(
                "debug.breakpoint.add",
                {
                    "address": address,
                    "condition": {
                        "register": register.lower(),
                        "mask": number(mask) if mask else 0xFFFFFFFF,
                        "equals": number(value),
                    },
                },
            )
        elif operation in ("remove", "clear"):
            for entry in rows:
                if entry["condition"] is not None and (
                    address is None or address == entry["address"]
                ):
                    self.call("debug.breakpoint.remove", {"address": entry["address"]})
        if operation != "list":
            rows = self._native("bp-details")
        return [r for r in rows if r["condition"] is not None]

    @classmethod
    def rev17818(
        cls,
        image: str | Path,
        *,
        ocrom: str | Path,
        executable: str | Path = "aspem-cli",
        restore_state: str | Path | None = None,
        timeout: float = 30.0,
    ) -> Calculator:
        """Use the raw Hynix Rev 17818 backup profile shared with Qt and CLI."""
        return cls(
            image,
            ocrom=ocrom,
            executable=executable,
            restore_state=restore_state,
            timeout=timeout,
            nand_profile="h27u1g8f2b-cs0",
            nand_format="stmp3770-ecc4",
            chip_id=0x37B00002,
        )

    def status(self) -> dict[str, Any]:
        return cast(dict[str, Any], self.call("machine.status"))

    def info(self) -> dict[str, Any]:
        return cast(dict[str, Any], self.call("machine.info"))

    def boot(self, slots: int = STOCK_BOOT_SLOTS) -> dict[str, Any]:
        """Advance the Rev 17818 startup budget, respecting all debugger stops."""
        return cast(dict[str, Any], self.advance(slots)["state"])

    def run(self, slots: int | None = None, *, cycles: int | None = None) -> dict[str, Any]:
        """Slots return the detailed Aspem stop record. Cycles return the current state."""
        if (slots is None) == (cycles is None):
            raise AgentError("invalid_params", "Supply exactly one of slots or cycles")
        if cycles is not None:
            return cast(dict[str, Any], self.call("machine.run", {"cycles": cycles}))
        return cast(dict[str, Any], self.call("machine.run", {"slots": slots}))

    def step(self) -> dict[str, Any]:
        return cast(dict[str, Any], self.call("machine.step")["state"])

    def restart(self) -> dict[str, Any]:
        return cast(dict[str, Any], self.call("machine.restart"))

    def capture(self, fmt: str = "png") -> bytes:
        result = self.call("display.capture", {"format": fmt})
        return base64.b64decode(result["data"], validate=True)

    def save_state(self, path: str | Path) -> None:
        self.call("snapshot.save", {"path": str(path)})

    def load_state(self, path: str | Path) -> None:
        self.call("snapshot.load", {"path": str(path)})

    def advance(self, slots: int) -> dict[str, Any]:
        """Run a long SDK budget in bounded requests, stopping on the first debug hit.

        The timeout applies separately to each request. Completed chunks are
        retained if a later request fails. The JSONL per-request limit is unchanged.
        """
        remaining = _uint(slots, (1 << 63) - 1)
        with self._lock:
            while True:
                count = min(remaining, MAX_RUN_SLOTS)
                result = self.run(count)
                remaining -= result["completed_slots"]
                if (
                    result["reason"] != "budget"
                    or not remaining
                    or result["completed_slots"] != count
                ):
                    return {
                        **result,
                        "requested_slots": slots,
                        "completed_slots": slots - remaining,
                    }

    def tap(
        self, key: str, hold_slots: int = DEFAULT_HOLD, settle_slots: int = DEFAULT_SETTLE
    ) -> dict[str, Any]:
        return cast(
            dict[str, Any],
            self.call(
                "keyboard.tap", {"key": key, "hold_slots": hold_slots, "settle_slots": settle_slots}
            ),
        )

    def screenshot(self, path: str | Path) -> None:
        data = self.capture()
        with Path(path).open("xb") as stream:
            stream.write(data)

    def close(self) -> None:
        with self._lock:
            if not self._closed:
                with contextlib.suppress(AgentError):
                    self._native("quit")
            self._terminate()
            if self._process.stdin is not None:
                self._process.stdin.close()
            if self._process.stdout is not None:
                self._process.stdout.close()
            self._reader.join(timeout=1)

    def __enter__(self) -> Calculator:
        return self

    def __exit__(self, *_args: object) -> None:
        self.close()
