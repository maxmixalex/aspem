"""End-to-end interpreter, variable and LCD check on disposable Rev 17818 media."""

from __future__ import annotations

import argparse
import json
import tempfile
from pathlib import Path

from aspem_agent import Calculator


def check(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("exe", "nand", "ocrom", "restore-state"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--save-break", type=Path, help="Save a private snapshot at RETURN")
    args = parser.parse_args()
    program = "EXPORT TEST7()\nBEGIN\nLOCAL X,Y;\nX:=12;\nY:=X+4;\nX:=Y+1;\nRETURN X;\nEND;"
    with (
        tempfile.TemporaryDirectory() as tmp,
        Calculator(
            args.nand,
            ocrom=args.ocrom,
            executable=args.exe,
            restore_state=args.restore_state,
            nand_profile="h27u1g8f2b-cs0",
            nand_format="stmp3770-ecc4",
            chip_id=0x37B00002,
            timeout=300,
        ) as calc,
    ):
        calc.advance(50_000_000)
        for key, flag in [
            ("shift", "left"),
            ("shift", ""),
            ("alpha", "upper"),
            ("shift", "lower"),
            ("alpha", "lower"),
            ("alpha", ""),
        ]:
            calc.tap(key, 10_000_000, 25_000_000)
            indicators = calc.call("display.annunciators")
            print(key, indicators["mask"], flush=True)
            check(indicators[flag] if flag else not indicators["mask"] & 15, "Unexpected modifier")
        source = Path(tmp) / "test.txt"
        source.write_bytes(program.encode("utf-16le"))
        calc.call("storage.import_program", {"name": "TEST7", "path": str(source)})
        calc.advance(50_000_000)
        calc.call("program.debug", {"name": "TEST7"})
        for step, expected in [
            (2, {"X": "0", "Y": "0"}),
            (3, {"X": "12", "Y": "0"}),
            (4, {"X": "12", "Y": "16"}),
            (5, {"X": "17", "Y": "16"}),
        ]:
            result = calc.call("program.until", {"statement": step, "max_steps": 2})
            print(result["reason"], result["view"]["frames"], flush=True)
            check(result["reason"] == "statement", "Statement not reached")
            frame = result["view"]["frames"][-1]
            check(frame["function"] == "TEST7", "Wrong function")
            check(
                {v["name"]: v["value"] for v in frame["locals"]} == expected, "Wrong local values"
            )
            check(
                bytes.fromhex(result["view"]["source_utf16le"]) == source.read_bytes(),
                "Cached source differs",
            )
        if args.save_break:
            calc.call("snapshot.save", {"path": str(args.save_break)})
        calc.call("program.control", {"action": "step"})
        check(not calc.call("program.inspect")["frames"], "Debugger did not exit")
        calc.call("variable.store", {"name": "A", "value": -42})
        before = calc.call("machine.status")
        view = calc.call("program.inspect")
        check(view["globals"][0]["value"] == "-42", "Unexpected HOME variable")
        raw = calc.call("storage.read_object", {"key": "0a00"})
        mem = calc.call("memory.read", {"address": view["globals"][0]["address"], "count": 16})
        # Immediately after A is assigned, the runtime flags of the
        # in-memory object differ from those of the serialized HID object.
        # Check each complete encoding, including its own third byte.
        check(raw["data"] == "000101ff010000000000000000002004", "Wrong HID encoding of -42")
        check(
            mem["hex"] in ("000102ff010000000000000000002004", raw["data"]),
            "Wrong interpreter encoding of -42",
        )
        check(calc.call("machine.status") == before, "Inspection changed guest state")
        print(json.dumps({"statements": 4, "variables": len(view["globals"]), "hid_matches": True}))


if __name__ == "__main__":
    main()
