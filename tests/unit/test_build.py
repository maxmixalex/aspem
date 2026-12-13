from pathlib import Path

from build import copy_changed, native_files, overlays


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
