"""Exercise a private Rev 17818 Hynix backup using only the public SDK."""

from __future__ import annotations

import argparse
import hashlib
import json
import tempfile
from pathlib import Path

from aspem_agent import Calculator


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(ok: bool, message: str) -> None:
    if not ok:
        raise RuntimeError(message)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", default="aspem-cli")
    parser.add_argument("--nand", required=True, type=Path)
    parser.add_argument("--ocrom", required=True, type=Path)
    parser.add_argument("--restore-state", type=Path, help="Optional matching HOME state")
    parser.add_argument("--expected-lcd", help="Optional SHA-256 of the raw HOME result frame")
    args = parser.parse_args()
    inputs = [args.nand, args.ocrom]
    before = [digest(path) for path in inputs]

    def session(state: Path | None) -> Calculator:
        return Calculator(
            args.nand,
            ocrom=args.ocrom,
            executable=args.exe,
            restore_state=state,
            nand_profile="h27u1g8f2b-cs0",
            nand_format="stmp3770-ecc4",
            chip_id=0x37B00002,
            timeout=300,
        )

    with tempfile.TemporaryDirectory() as temporary:
        state = Path(temporary) / "home.aspstate"
        source = Path(temporary) / "test.txt"
        with session(args.restore_state) as calc:
            if args.restore_state is None:
                calc.advance(1_020_000_000)
                for key in ("home", "2", "+", "3", "enter"):
                    calc.tap(key, 10_000_000, 25_000_000)
                calc.advance(50_000_000)
            lcd = calc.call("display.digest")
            if args.expected_lcd:
                require(lcd["sha256"] == args.expected_lcd, "Unexpected LCD result")
            baseline = calc.call("machine.status")
            require(baseline["ocrom"]["unbacked_reads"] == 0, "Missing ROM backing")
            devices = calc.call("debug.peripherals")
            require(len(devices) == 27, "Device inventory changed")
            count = 0
            for device in devices:
                fields = calc.call("debug.peripheral", {"base": device["base"]})["fields"]
                require(len(fields) == device["field_count"] > 0, "Incomplete peripheral view")
                count += len(fields)
            require(calc.call("machine.status") == baseline, "Inspection altered the guest")
            calc.call("snapshot.save", {"path": str(state)})
            calc.call("debug.trace.start", {"mode": "data"})
            traced = calc.advance(50_000_000)["state"]
            trace = calc.call("debug.trace.read")["info"]
            require(trace["count"] > 0, "Empty CPU data trace")
            final_lcd = calc.call("display.digest")
        with session(state) as replay:
            require(replay.call("display.digest") == lcd, "Restored LCD mismatch")
            plain = replay.advance(50_000_000)["state"]
            for field in ("cpu", "slots", "activity", "ocrom"):
                require(traced[field] == plain[field], f"Replay mismatch in {field}")
            require(replay.call("display.digest") == final_lcd, "Trace changed LCD")
            objects = replay.call("storage.list")["entries"]
            require(replay.call("machine.status") == plain, "Catalog altered the live guest")
            name = next(
                f"AP{i:06}"
                for i in range(513)
                if all(d["name"].upper() != f"AP{i:06}" for d in objects)
            )
            payload = f"EXPORT {name}()\nBEGIN\n RETURN 2+3;\nEND;".encode("utf-16le")
            source.write_bytes(payload)
            replay.call("storage.import_program", {"name": name, "path": str(source)})
            updated = replay.call("storage.list")["entries"]
            require(len(updated) == len(objects) + 1, "Unexpected catalog count")
            key = next(d["key"] for d in updated if d["kind"] == 6 and d["name"] == name)
            result = replay.call("storage.read_program", {"key": key})
            require(bytes.fromhex(result["data"]) == payload, "Program readback mismatch")
    require(before == [digest(path) for path in inputs], "Input changed")
    print(
        json.dumps(
            {
                "lcd": lcd,
                "devices": len(devices),
                "fields": count,
                "data_trace": trace,
                "catalog": [len(objects), len(updated)],
                "program_bytes": len(payload),
                "continuation_slots": 50_000_000,
                "inputs_unchanged": True,
            }
        )
    )


if __name__ == "__main__":
    main()
