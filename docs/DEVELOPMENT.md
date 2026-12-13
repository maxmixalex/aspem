# Development

The active implementation is native/ and frontend/. The former QEMU runtime,
integration patch set and submodule have been removed from this source tree.
The exact previous reference is commit bcc2ffe0e19bbc7c121cc041abec081fc9e7b6d9;
keep any differential reference build in a separate checkout.

Build and test locally before publishing changes:

    python -m pip install --group dev
    python build.py build
    python build.py test
    python build.py format-check
    python build.py lint
    python build.py tidy

Use --headless for a non-Qt build, --debug for Debug, and --cc/--cxx to select
the compiler. The desktop is the default. The build script uses ordinary CMake
and Ninja; no nested emulator checkout, generated source overlay or shell
translation is required. Package stages a local install, not a published release.

The 177 historical peripheral contracts now call the native library through
ctypes, without qtest sockets or subprocesses. Historical QTestMachine naming
and options are test-harness compatibility only. Boot contracts read actual
loader metadata and NAND tests inspect the simulator-owned bytes and reopen
exported synthetic fixtures. Source input images in the application remain
read-only. The C++ core test verifies an executed synthetic ARM program and
basic machine services; it does not qualify arbitrary ARMv5 firmware.
