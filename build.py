#!/usr/bin/env python3
"""Aspem's single developer entry point; QEMU remains an unmodified pinned dependency."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tarfile
from collections.abc import Iterable
from pathlib import Path

from build_helpers import (
    collect_release_files,
    find_executable,
    parse_objdump_dll_names,
    prepend_path_entries,
    resolve_bash,
    runtime_path_entries_for_bash,
    to_msys_path,
)

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
SOURCE = BUILD / "qemu"
OBJECTS = SOURCE / "build"
UPSTREAM = ROOT / "ThirdParty" / "qemu"
WINDOWS = os.name == "nt" or os.environ.get("MSYSTEM", "").upper().startswith(
    ("MINGW", "UCRT", "CLANG")
)
BINARY = OBJECTS / ("qemu-system-arm.exe" if WINDOWS else "qemu-system-arm")
NATIVE_SUFFIXES = {".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hxx"}
PYTHON_PATHS = ["build.py", "build_helpers.py", "tools", "tests"]


def run(
    command: Iterable[str | Path], *, cwd: Path = ROOT, env: dict[str, str] | None = None
) -> None:
    args = [str(value) for value in command]
    print("+", shlex.join(args), flush=True)
    subprocess.run(args, cwd=cwd, env=env, check=True)


def capture(command: Iterable[str | Path], *, cwd: Path = ROOT) -> str:
    return subprocess.check_output([str(value) for value in command], cwd=cwd, text=True).strip()


def tool(*names: str) -> str:
    for name in names:
        result = shutil.which(name)
        if result:
            return result
    raise FileNotFoundError("Required tool: " + " or ".join(names))


def shell_env() -> tuple[str, dict[str, str]]:
    env = dict(os.environ)
    if not WINDOWS:
        return tool("bash"), env
    bash = resolve_bash(env)
    env["PATH"] = prepend_path_entries(env.get("PATH", ""), runtime_path_entries_for_bash(bash))
    env.setdefault("CHERE_INVOKING", "1")
    return bash, env


def shell_run(command: Iterable[str | Path], cwd: Path) -> None:
    bash, env = shell_env()
    args = [
        to_msys_path(value) if isinstance(value, Path) and WINDOWS else str(value)
        for value in command
    ]
    directory = to_msys_path(cwd) if WINDOWS else str(cwd)
    run([bash, "-lc", "cd " + shlex.quote(directory) + " && " + shlex.join(args)], env=env)


def overlays() -> list[Path]:
    return sorted(
        path
        for directory in ("hw", "include", "contrib")
        for path in (ROOT / "src" / directory).rglob("*")
        if path.is_file()
    )


def native_files() -> list[Path]:
    return sorted(
        path
        for directory in ("src", "tests/baremetal", "frontend")
        for path in (ROOT / directory).rglob("*")
        if path.suffix in NATIVE_SUFFIXES
    )


def copy_changed(source: Path, target: Path) -> None:
    if target.is_file() and source.read_bytes() == target.read_bytes():
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def prepare() -> None:
    """Recreate QEMU only when its pin, integration patches or overlay layout changes."""
    pin = capture(["git", "rev-parse", "HEAD:ThirdParty/qemu"])
    if not (UPSTREAM / "configure").is_file():
        run(["git", "submodule", "update", "--init", "--depth=1", "ThirdParty/qemu"])
    actual = capture(["git", "-C", UPSTREAM, "rev-parse", "HEAD"])
    if actual != pin:
        raise RuntimeError("QEMU submodule is not at its committed pin; update it explicitly")
    patches = sorted((ROOT / "patches").glob("*.patch"))
    files = overlays()
    stamp = BUILD / "qemu-source.json"
    identity = {
        "qemu": pin,
        "patches": {path.name: hashlib.sha256(path.read_bytes()).hexdigest() for path in patches},
        "overlay": [path.relative_to(ROOT / "src").as_posix() for path in files],
    }
    desired = json.dumps(identity, indent=2, sort_keys=True) + "\n"
    if not (SOURCE / "configure").is_file() or not stamp.exists() or stamp.read_text() != desired:
        BUILD.mkdir(exist_ok=True)
        stamp.unlink(missing_ok=True)
        if SOURCE.exists():
            shutil.rmtree(SOURCE)
        archive = BUILD / "qemu-source.tar"
        try:
            run(["git", "-C", UPSTREAM, "archive", "--format=tar", "-o", archive, pin])
            SOURCE.mkdir()
            with tarfile.open(archive) as stream:
                stream.extractall(SOURCE, filter="data")
            for patch in patches:
                # The inherited QEMU integration diffs use GNU patch context semantics.
                # The source is the exact pinned commit; rejects remain fatal.
                shell_run(["patch", "--batch", "--forward", "-p1", "-i", patch], SOURCE)
            expected = {
                "system/vl.c": "ac6e9a5ff863b9507427eb61769d28488fef0b784ce6dcbb2dd7227ac581fd8c",
                "target/arm/helper.c": "d305f6efce65aa26935adac640c5a95b0d7f53caecbea68f121cc5df90e7e0af",
            }
            for relative, digest in expected.items():
                actual = hashlib.sha256((SOURCE / relative).read_bytes()).hexdigest()
                if actual != digest:
                    raise RuntimeError(f"QEMU integration source hash mismatch: {relative}")
        finally:
            archive.unlink(missing_ok=True)
        stamp.write_text(desired)
    for path in files:
        copy_changed(path, SOURCE / path.relative_to(ROOT / "src"))


def configure(args: argparse.Namespace) -> None:
    prepare()
    flags = [
        "--target-list=arm-softmmu",
        "--without-default-features",
        "--enable-tcg",
        "--enable-system",
        "--enable-pixman",
        "--enable-fdt",
        "--enable-vnc",
        "--enable-plugins",
        "--disable-docs",
        "--disable-tools",
        "--disable-guest-agent",
        "--audio-drv-list=",
        "--disable-install-blobs",
        "--enable-werror",
        "-Dbuildtype=" + ("debug" if args.debug else "release"),
    ]
    if args.gui:
        flags.append("--enable-gtk")
    if args.cc:
        flags.append("--cc=" + args.cc)
    if args.cxx:
        flags.append("--cxx=" + args.cxx)
    if args.sanitizers:
        flags.append("--enable-sanitizers")
    if args.debug:
        flags.append("--enable-debug")
    marker = OBJECTS / ".aspem-configure.json"
    desired = json.dumps(flags) + "\n"
    if marker.exists() and marker.read_text() == desired and (OBJECTS / "build.ninja").is_file():
        return
    if OBJECTS.exists():
        shutil.rmtree(OBJECTS)
    OBJECTS.mkdir(parents=True)
    shell_run([SOURCE / "configure", *flags], OBJECTS)
    marker.write_text(desired)


def compile_entries(
    database: Path, allowed: set[Path]
) -> list[dict[str, str]]:
    entries: list[dict[str, str]] = json.loads(database.read_text())
    return [
        row
        for row in entries
        if (Path(row["directory"]) / row["file"]).resolve() in allowed
    ]


def maintained_entries() -> list[dict[str, str]]:
    allowed = {
        (SOURCE / path.relative_to(ROOT / "src")).resolve()
        for path in overlays()
        if path.suffix in {".c", ".cc", ".cpp", ".cxx"}
    }
    entries = compile_entries(OBJECTS / "compile_commands.json", allowed)
    if not entries:
        raise RuntimeError("No maintained translation units in QEMU compile database")
    return entries


def object_targets(entries: list[dict[str, str]], directory: Path) -> list[str]:
    targets: set[str] = set()
    for entry in entries:
        output = entry.get("output")
        if not output:
            command = shlex.split(entry["command"], posix=not WINDOWS)
            output = command[command.index("-o") + 1].strip('"')
        target = (Path(entry["directory"]) / output).resolve().relative_to(directory.resolve())
        targets.add(target.as_posix())
    return sorted(targets)


def build(args: argparse.Namespace) -> None:
    configure(args)
    command = ["ninja", "-j", str(args.jobs), "-k", "0"]
    # Compile our maintained devices first, collecting independent diagnostics
    # without waiting for all unrelated QEMU objects.
    shell_run([*command, *object_targets(maintained_entries(), OBJECTS)], OBJECTS)
    shell_run([*command, BINARY.name], OBJECTS)
    if not BINARY.is_file():
        raise RuntimeError(f"Expected emulator binary: {BINARY}")


def python(*args: str, env: dict[str, str] | None = None) -> None:
    run([sys.executable, *args], env=env)


def host_tests() -> None:
    python("-m", "pytest", "tests/unit", "-q")
    python("-m", "pytest", "tests/stmp3770_contract", "--collect-only", "-q")


def test(args: argparse.Namespace) -> None:
    build(args)
    env = dict(os.environ)
    env.update(ASPEM_QEMU_BINARY=str(BINARY), ASPEM_QEMU_CWD=str(OBJECTS))
    python("-m", "pytest", "tests/unit", "-q")
    python("-m", "pytest", "tests/stmp3770_contract", "-q", env=env)


def format_code(check: bool) -> None:
    formatter = tool("clang-format-18", "clang-format")
    files = native_files()
    flags = ["--dry-run", "--Werror"] if check else ["-i"]
    for index in range(0, len(files), 32):
        run([formatter, *flags, *files[index : index + 32]])
    python("-m", "ruff", "format", *(["--check"] if check else []), *PYTHON_PATHS)


def lint() -> None:
    commands = [
        [sys.executable, "-m", "ruff", "check", *PYTHON_PATHS],
        [sys.executable, "-m", "mypy"],
    ]
    results = [subprocess.run(command, cwd=ROOT, check=False).returncode for command in commands]
    if any(results):
        raise SystemExit(1)


def tidy(args: argparse.Namespace) -> None:
    configure(args)
    units = sorted(
        {(Path(row["directory"]) / row["file"]).resolve() for row in maintained_entries()}
    )
    checker = tool("clang-tidy-18", "clang-tidy")
    results = [
        subprocess.run(
            [checker, "-p", str(OBJECTS), "--config-file=" + str(ROOT / ".clang-tidy"), str(unit)],
            cwd=ROOT,
            check=False,
        ).returncode
        for unit in units
    ]
    if any(results):
        raise SystemExit(1)


def package(args: argparse.Namespace) -> None:
    """Stage a local package, never copy private guest images or publish a release."""
    build(args)
    dest = BUILD / "Aspem"
    if dest.exists():
        shutil.rmtree(dest)
    dest.mkdir()
    _, env = shell_env()

    def imports(path: Path) -> list[str]:
        objdump = find_executable("objdump", env.get("PATH", ""))
        result = subprocess.check_output([objdump, "-p", str(path)], env=env, text=True)
        return parse_objdump_dll_names(result)

    for source, relative in collect_release_files(
        OBJECTS,
        dependency_names=imports(BINARY) if WINDOWS else [],
        path_env=env.get("PATH", ""),
        os_name="nt" if WINDOWS else "posix",
        import_reader=imports if WINDOWS else None,
        binary_dest_name=Path("bin/Aspem-runtime.exe") if WINDOWS else "Aspem",
        dependency_dest_dir="bin" if WINDOWS else None,
    ):
        target = dest / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    if WINDOWS:
        run(
            [
                find_executable("gcc", env.get("PATH", "")),
                "-municode",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                ROOT / "src/tools/aspem-launcher.c",
                "-lshell32",
                "-o",
                dest / "Aspem.exe",
            ],
            env=env,
        )
    for name in ("LICENSE", "LICENSES.md", "README.md"):
        shutil.copy2(ROOT / name, dest / name)
    shutil.copy2(UPSTREAM / "COPYING", dest / "QEMU-COPYING")
    shutil.copy2(UPSTREAM / "LICENSE", dest / "QEMU-LICENSE")
    print(f"Local staging directory: {dest}")


def baremetal() -> None:
    cc = tool("arm-none-eabi-gcc")
    objcopy = tool("arm-none-eabi-objcopy")
    tests = ROOT / "tests/baremetal"
    for path in sorted(tests.glob("*/*.c")):
        if path.parent.name == "common":
            continue
        target = BUILD / "tests/baremetal" / path.parent.name / path.stem
        target.parent.mkdir(parents=True, exist_ok=True)
        script = (
            tests / "nand/nand_payload.ld"
            if path.stem == "nand_payload"
            else tests / "common/stmp3770.ld"
        )
        elf = target.with_suffix(".elf")
        run(
            [
                cc,
                "-mcpu=arm926ej-s",
                "-mthumb-interwork",
                "-nostdlib",
                "-ffreestanding",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                tests,
                "-T",
                script,
                path,
                tests / "common/uart.c",
                "-o",
                elf,
            ]
        )
        run([objcopy, "-O", "binary", elf, target.with_suffix(".bin")])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "command",
        choices=[
            "prepare",
            "configure",
            "build",
            "host-test",
            "test",
            "baremetal",
            "format",
            "format-check",
            "lint",
            "tidy",
            "check",
            "package",
            "clean",
        ],
    )
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument("--debug", action="store_true")
    parser.add_argument("--gui", action="store_true", help="enable QEMU GTK display backend")
    parser.add_argument("--cc")
    parser.add_argument("--cxx")
    parser.add_argument("--sanitizers", action="store_true")
    args = parser.parse_args()
    if not 1 <= args.jobs <= 128:
        parser.error("--jobs must be between 1 and 128")
    if args.command == "prepare":
        prepare()
    elif args.command == "configure":
        configure(args)
    elif args.command == "build":
        build(args)
    elif args.command == "host-test":
        host_tests()
    elif args.command == "test":
        test(args)
    elif args.command == "baremetal":
        baremetal()
    elif args.command == "format":
        format_code(False)
    elif args.command == "format-check":
        format_code(True)
    elif args.command == "lint":
        lint()
    elif args.command == "tidy":
        tidy(args)
    elif args.command == "check":
        format_code(True)
        lint()
        host_tests()
    elif args.command == "package":
        package(args)
    elif args.command == "clean" and BUILD.exists():
        shutil.rmtree(BUILD)


if __name__ == "__main__":
    main()
