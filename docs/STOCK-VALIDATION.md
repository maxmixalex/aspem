# Original firmware and headless CLI validation

The native core is independent of QEMU and runs the original guest code.
The first headless validation used locally retained, unmodified original
HP 39gII SB1.1 images. No proprietary firmware, physical NAND dump or user
data is included in this repository.

## Observed execution

| Firmware | Integrity checks | Boot commands | Returned CALL | Post-boot slots | Guest instructions (total) | CPU diagnostic stop | LCD |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- |
| Rev 17818 | Pass | 18 | 1 | 100,000,000 | 15,123,489 | None | Blank |
| Rev 19148 | Pass | 18 | 1 | 100,000,000 | 15,123,738 | None | Blank |

Both CALLs ran 5,172,242 instructions and returned through the modeled
functional ROM call boundary. Both CLI invocations completed with exit code
zero. The modeled virtual time was 2,103,444,840 ns; each run recorded three
architectural exceptions, not unsupported-operation diagnostic stops.

These results are from original SB execution with blank virtual NAND and
the selected Hynix/Samsung profile respectively. They do **not** qualify
cold boot from a complete original system image, HOME, user applications
or physical-device compatibility. The virtual LCD did not show a usable
system screen. The physical raw NAND dump is not a normalized main/OOB
image; ECC interpretation and a verified input conversion are separate
qualification requirements. Do not use a modified Aspex checkpoint as
evidence of an original system boot.

## Changes and regression coverage

- The keyed plaintext-header SB1.1 path checks image structure, header and
  image digests, dictionary MAC, TAG and command integrity, and LOAD CRC.
  CALL executes original guest instructions and must actually return;
  SRAM mirror loading and JUMP are modeled without altering the firmware.
  Legacy synthetic fixture loading remains separate.
- The ARM926 TLB uses one shared translation table with eight lockdown
  entries, separate lookup hints and the architectural unified invalidation
  operations. Replacement policy is a functional approximation.
- The CLI supports structured JSON, separate read-only NAND input, explicit
  NAND profile/chip identity, entry address, PGM output and NAND export.
  Output paths must not overwrite existing files.
- Synthetic regressions exercise a returning Thumb CALL, mirrored SRAM
  entry, malformed original-format containers, unified instruction/data
  TLB behavior, lockdown and invalidation, CLI argument validation and
  JSON/frame output.

Run headless tests without installing or building Qt:

    python build.py test --headless --jobs 2 --cc clang-18 --cxx clang++-18
    build/native/aspem-cli --help

A successful headless run does not imply Qt or desktop validation.
