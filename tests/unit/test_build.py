"""Check the standalone source layout and build input scope."""

from build import ROOT, native_files


def test_native_sources_are_present() -> None:
    files = native_files()
    assert ROOT / "native/arm/cpu.c" in files
    assert ROOT / "native/platform/machine.c" in files
    assert ROOT / "frontend/qt/main.cpp" in files
    assert all("ThirdParty" not in path.parts for path in files)


def test_no_external_machine_backend() -> None:
    assert not (ROOT / ".gitmodules").exists()
    assert not (ROOT / "ThirdParty/qemu").exists()
    assert not (ROOT / "patches").exists()
    source = (ROOT / "CMakeLists.txt").read_text()
    assert "find_package(Qt6" in source
    assert "add_library(aspem-core" in source
    assert "QEMU" not in source
