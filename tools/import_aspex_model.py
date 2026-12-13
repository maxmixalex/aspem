"""One-time source migration, executed only for the fixed Aspex baseline."""

from __future__ import annotations

import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ASPEX = "2d83d698117b7f42817442387f004f5af1176e04"
EMUGII = "c1d2400d5bf5b6b5868792f61bdf2fe25be5dc99"


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="aspem-import-") as directory:
        cache = Path(directory)
        subprocess.run(["git", "init", "--bare", str(cache)], check=True)
        subprocess.run(
            ["git", "-C", str(cache), "fetch", "--depth=1", "--no-tags",
             "https://github.com/maxmixalex/aspex.git", ASPEX],
            check=True,
        )

        def source(path: str) -> bytes:
            return subprocess.check_output(
                ["git", "-C", str(cache), "show", f"{ASPEX}:emulator/{path}"]
            )

        lock = json.loads(source("sources.lock.json"))
        assert lock["source_pins"]["EmuGII"] == EMUGII
        qemu = subprocess.check_output(
            ["git", "rev-parse", "HEAD:ThirdParty/qemu"], cwd=ROOT, text=True
        ).strip()
        assert qemu == lock["source_pins"]["QEMU"]
        rows = lock["aspex_patch_order"]
        assert len(rows) == 20
        for row in rows:
            data = source(row["path"])
            assert hashlib.sha256(data).hexdigest() == row["sha256"], row["path"]
            patch = cache / Path(row["path"]).name
            patch.write_bytes(data)
            subprocess.run(
                ["git", "apply", "--check", "--directory=src", str(patch)],
                cwd=ROOT, check=True,
            )
            subprocess.run(
                ["git", "apply", "--directory=src", str(patch)],
                cwd=ROOT, check=True,
            )
            print("Applied", row["path"], flush=True)
        verified = 0
        for row in lock["critical_model_files"]:
            path = ROOT / "src" / row["path"]
            if row["path"] == "hw/arm/stmp3770-board.c" or not path.is_file():
                continue
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
            assert actual == row["sha256"], row["path"]
            verified += 1
        board = (ROOT / "src/hw/arm/stmp3770-board.c").read_text()
        assert "functional_sb_reset" in board and "stmp3770_board_reset" in board
        assert "stmp3770_open_default_flash" not in board
        assert "stmp3770_default_file" not in board
        lines = [
            "# Aspex hardware model migration",
            "",
            f"Source: [Aspex {ASPEX[:7]}](https://github.com/maxmixalex/aspex/commit/{ASPEX}).",
            f"Original EmuGII baseline: {EMUGII}. QEMU: {qemu}.",
            "",
            "All 20 patches were applied directly to the maintained src/ overlay in lock order.",
            "No second model-patch stack or Aspex runtime/installer is required.",
            f"Before formatting, {verified} overlay files matched the Aspex final source hashes.",
            "The board file intentionally retains Aspem's explicit-media cleanup and also",
            "receives both reset-lifecycle patches. QEMU-owned integration files remain",
            "covered by the pinned dependency and pre-existing integration patches.",
            "",
            "| Patch | Original SHA-256 |",
            "| --- | --- |",
        ]
        lines.extend(f"| {row['path']} | {row['sha256']} |" for row in rows)
        lines.extend([
            "",
            "The port includes focused synthetic RTC, USB, power/GPIO, NAND profile,",
            "and NAND program/erase regression tests in the existing qtest suite.",
            "These checks do not establish original Boot ROM execution or physical ECC.",
        ])
        (ROOT / "docs/ASPEX-MIGRATION.md").write_text("\n".join(lines) + "\n")
        print(f"Verified {verified} exact pre-format overlay files; applied {len(rows)} patches.")


if __name__ == "__main__":
    main()
