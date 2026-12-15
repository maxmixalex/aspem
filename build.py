#!/usr/bin/env python3
"""Aspem's native build, test and source-quality entry point."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from collections.abc import Iterable
from pathlib import Path

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build" / "native"
PYTHON_PATHS = ["build.py", "tools", "tests", "python"]
NATIVE_SUFFIXES = {".c", ".h", ".cc", ".cpp", ".hpp", ".cxx"}


def run(command: Iterable[str | Path], *, env: dict[str, str] | None = None) -> None:
    subprocess.run([str(part) for part in command], cwd=ROOT, env=env, check=True)


def tool(*names: str) -> str:
    for name in names:
        path = shutil.which(name)
        if path:
            return path
    raise FileNotFoundError("Required tool: " + " or ".join(names))


def native_files() -> list[Path]:
    return sorted(
        path
        for folder in ("native", "frontend")
        for path in (ROOT / folder).rglob("*")
        if path.is_file() and path.suffix in NATIVE_SUFFIXES
    )


def configure(*, headless: bool, cc: str | None, cxx: str | None, debug: bool) -> None:
    command: list[str | Path] = [
        "cmake",
        "-S",
        ROOT,
        "-B",
        BUILD,
        "-G",
        "Ninja",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
        "-DASPEM_QT=" + ("OFF" if headless else "ON"),
        "-DCMAKE_BUILD_TYPE=" + ("Debug" if debug else "Release"),
    ]
    if cc:
        command.append("-DCMAKE_C_COMPILER=" + cc)
    if cxx:
        command.append("-DCMAKE_CXX_COMPILER=" + cxx)
    run(command)


def test() -> None:
    run(["ctest", "--test-dir", BUILD, "--output-on-failure"])
    run([sys.executable, "-m", "pytest", "-q"])


def format_sources(check: bool) -> None:
    command = [tool("clang-format-18", "clang-format")]
    command.extend(["--dry-run", "--Werror"] if check else ["-i"])
    paths = native_files()
    for offset in range(0, len(paths), 50):
        run([*command, *paths[offset : offset + 50]])
    run([sys.executable, "-m", "ruff", "format", *(["--check"] if check else []), *PYTHON_PATHS])


def lint() -> None:
    run([sys.executable, "-m", "ruff", "check", *PYTHON_PATHS])
    run([sys.executable, "-m", "mypy"])


def tidy() -> None:
    database = json.loads((BUILD / "compile_commands.json").read_text())
    paths = sorted({Path(entry["file"]).resolve() for entry in database} & set(native_files()))
    checker = tool("clang-tidy-18", "clang-tidy")
    for path in paths:
        run([checker, "-p", BUILD, path])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action",
        choices=[
            "configure",
            "build",
            "test",
            "host-test",
            "format",
            "format-check",
            "lint",
            "tidy",
            "check",
            "clean",
            "package",
        ],
    )
    parser.add_argument("--headless", action="store_true", help="Build CLI and core only")
    parser.add_argument("--cc")
    parser.add_argument("--cxx")
    parser.add_argument("--debug", action="store_true")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    action = args.action
    if action == "clean":
        shutil.rmtree(BUILD, ignore_errors=True)
        return
    if action == "host-test":
        run([sys.executable, "-m", "pytest", "tests/unit", "-q"])
        return
    if action in ("format", "format-check"):
        format_sources(action == "format-check")
        return
    if action == "lint":
        lint()
        return
    configure(headless=args.headless, cc=args.cc, cxx=args.cxx, debug=args.debug)
    if action == "configure":
        return
    if action == "tidy":
        tidy()
        return
    run(["cmake", "--build", BUILD, "--parallel", str(args.jobs)])
    if action in ("test", "check", "package"):
        test()
    if action == "check":
        format_sources(True)
        lint()
        tidy()
    if action == "package":
        run(["cmake", "--install", BUILD, "--prefix", ROOT / "build" / "package"])
        run(["cpack", "--config", BUILD / "CPackConfig.cmake", "-B", ROOT / "dist"])


if __name__ == "__main__":
    main()
