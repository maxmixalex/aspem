# Aspem hardware tests

The tests use synthetic inputs only; no proprietary guest media is needed.

- `unit/`: host build, packaging and incremental preparation checks.
- `baremetal/`: ARM test programs, built using arm-none-eabi-gcc and objcopy.
- `stmp3770_contract/`: QEMU qtest register, interrupt and peripheral contracts.

Run from the repository root:

```sh
python build.py host-test
python build.py baremetal
python build.py test
```

`host-test` runs unit tests and collects (does not execute) the hardware contracts.
`test` builds the emulator and executes the full contract suite. Bare-metal
tests are built independently, and can be run using `-M stmp3770 -kernel <test.bin>`.

The direct pytest invocation accepts `ASPEM_QEMU_BINARY`, `ASPEM_QEMU_CWD` and
`ASPEM_QTEST_FILTER`. No default private firmware is mounted.
