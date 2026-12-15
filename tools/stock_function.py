"""Replay the HP Function app on a private copy of a Rev 17818 HOME state."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from aspem_agent import Calculator

# Grayscale LCD hashes for the documented private HOME, Function, empty F1,
# Chinese language, X tick spacing and table step. These are optional check
# values for a known fixture. Firmware and rendering always come from the guest.
REFERENCE = {
    "symb": "83772b088e08690fcfbe20c6c653d0dd002edfca10dbd9d066cbfdece216a448",
    "plot": "fa042e1328b6f7bedc845d274d20891081e320a39b9b688b37eb613df35b19d8",
    "num": "c23d48a5f6e1c7a4a2e2205bfc529803de56f3f2c986822e454ca0b6dfb5659d",
    "home": "8a84551402905ecd78ab610b86748d62ef878f7121c151f3082a306601e50eb9",
}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", default="aspem-cli")
    parser.add_argument("--nand", required=True, type=Path)
    parser.add_argument("--ocrom", required=True, type=Path)
    parser.add_argument("--restore-state", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path, help="New folder for private frames")
    parser.add_argument("--check-reference", action="store_true", help="Compare exact LCD frames")
    args = parser.parse_args()
    with Calculator(
        args.nand,
        ocrom=args.ocrom,
        executable=args.exe,
        restore_state=args.restore_state,
        nand_profile="h27u1g8f2b-cs0",
        nand_format="stmp3770-ecc4",
        chip_id=0x37B00002,
        timeout=300,
    ) as calc:
        args.output.mkdir(parents=True, exist_ok=False)
        frames = {}
        for key in ("symb", "variable", "square", "enter", "plot", "num", "home"):
            calc.tap(key, 10_000_000, 25_000_000)
            if key in ("symb", "plot", "num", "home"):
                calc.advance(50_000_000)
                calc.screenshot(args.output / f"{key}.png")
                frames[key] = calc.call("display.digest")["sha256"]
                if calc.call("machine.status")["ocrom"]["unbacked_reads"]:
                    raise RuntimeError(f"Missing OCROM backing at {key}")
        print(json.dumps(frames))
        if args.check_reference and frames != REFERENCE:
            raise RuntimeError("Unexpected LCD frames. Review the saved PNG files.")


if __name__ == "__main__":
    main()
