import json
from pathlib import Path

from build import compile_entries, copy_changed, native_files, object_targets, overlays


def test_overlay_scope() -> None:
    files = overlays()
    assert files
    assert all("src" in path.parts for path in files)
    assert all("ThirdParty" not in path.parts for path in files)
    assert not any(path.name.endswith("launcher.c") for path in files)


def test_native_format_scope() -> None:
    files = native_files()
    assert any(path.name.endswith("launcher.c") for path in files)
    assert all("ThirdParty" not in path.parts for path in files)


def test_unchanged_overlay_does_not_touch_incremental_build(tmp_path: Path) -> None:
    source = tmp_path / "source"
    target = tmp_path / "target" / "copy"
    source.write_bytes(b"original")
    copy_changed(source, target)
    stamp = target.stat().st_mtime_ns
    copy_changed(source, target)
    assert target.stat().st_mtime_ns == stamp
    source.write_bytes(b"updated")
    copy_changed(source, target)
    assert target.read_bytes() == b"updated"


def test_prioritize_only_maintained_compilation_units(tmp_path: Path) -> None:
    source = tmp_path / "src"
    objects = tmp_path / "build"
    objects.mkdir()
    entries = [
        {"directory": str(objects), "file": str(source / "owned.c"), "output": "lib/owned.o"},
        {
            "directory": str(objects),
            "file": str(source / "upstream.c"),
            "output": "lib/upstream.o",
        },
        {
            "directory": str(objects),
            "file": str(source / "owned.c"),
            "command": "cc -c ../src/owned.c -o lib/second.o",
        },
    ]
    database = objects / "compile_commands.json"
    database.write_text(json.dumps(entries))
    selected = compile_entries(database, {source / "owned.c"})
    assert object_targets(selected, objects) == ["lib/owned.o", "lib/second.o"]
