# Development

One Python CLI owns the build, native and Python checks, tests, staging and clean
operations. QEMU remains the pinned upstream submodule; generated QEMU files are
never a source editing location. The inherited QEMU integration patches use GNU
patch semantics on the exact pinned tree; rejects are fatal and the two
modified QEMU runtime/CPU files are checked against the Aspex source lock.

| Command | Purpose |
| --- | --- |
| `python build.py prepare` | Materialize pinned QEMU, apply integration patches, synchronize maintained overlay |
| `python build.py build` | Incremental native build with compiler warnings as errors |
| `python build.py host-test` | Host tests and hardware-test collection |
| `python build.py test` | Build and execute hardware contracts |
| `python build.py format` | Format C/C++ and Python |
| `python build.py format-check` | Check formatting without changes |
| `python build.py lint` | Ruff and strict mypy |
| `python build.py tidy --cc clang-18 --cxx clang++-18` | Analyze actual maintained QEMU translation units |
| `python build.py package` | Stage local binary and notices (no firmware) |
| `python build.py clean` | Remove only generated build output |

Native formatting and clang-tidy rules follow Emu98: LLVM, four spaces, 100
columns, analyzer, selected bugprone and performance checks, warnings as errors.
The Clang 18 Annex K API-replacement checker
(`security.insecureAPI.DeprecatedOrUnsafeBufferHandling`) is excluded because it
flags ordinary C library calls such as bounded `memcpy` and `memset`, even on
libcs without Annex K. The remaining analyzer security, buffer, null-pointer,
allocation and other correctness checks stay enabled; diagnostics remain errors.
The pinned QEMU source, generated sources and patch files are excluded from
blanket formatting. The actual maintained overlay is analyzed using QEMU's
compile database. Native builds compile maintained overlay objects first, collecting
all independent errors before linking the full emulator. The Windows launcher and bare-metal files are formatted and
their own compilers enforce warnings as errors.

Python follows Emu98's Ruff rules. Strict mypy currently gates the developer
entry point and its helper module; inherited research/test modules still need
annotation cleanup before they join the strict scope. A failed quality gate is
not a passing release.

Use a configured Linux or MSYS2 environment; install the dependencies in
the `dev` dependency group in `pyproject.toml` and clang-format/clang-tidy 18. Build with `--debug` and
`--sanitizers` for QEMU's ASan/UBSan build. GUI and cross-platform packaging
are separate compatibility work. Do not add private NAND or HP firmware to CI.
