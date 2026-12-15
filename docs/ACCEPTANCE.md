# Aspem desktop acceptance

Use a fresh extraction. Record the revision from BUILD.txt, host architecture,
Qt version, firmware revision and a checksum of your private inputs. Keep your
originals separate from exports. A pass on Rev 17818 covers that backup only.

## Quick start on Linux

The x86-64 development archive uses the system Qt 6 Widgets and OpenSSL 3
libraries. Run the following commands from the extracted directory. A Qt
platform plugin is needed for the interactive desktop.

```sh
bin/aspem-cli --version
QT_QPA_PLATFORM=offscreen bin/aspem-qt --smoke-test
QT_QPA_PLATFORM=offscreen bin/aspem-qt --smoke-test --language zh_CN
bin/aspem-qt --language zh_CN
```

The two synthetic checks require a desktop build with the Chinese catalog.
They do not require firmware. For the interactive pass use your own matching
backup and the [desktop guide](DESKTOP.md). Keep a copy of changed data
before closing or restarting.

| Area | Exercise | Check |
| --- | --- | --- |
| Setup | Open a matching Rev 17818 Hynix NAND + OCROM pair, add to library, reopen in a second window | Each window has its own machine. A missing input is identified. |
| Calculator | Let the original applications screen settle. Press Home, 2, +, 3, Enter | LCD shows 5 and the CPU panel reports zero missing OCROM reads. |
| Input | Click on-screen keys, hold keys on the host, release all keys, then switch windows | No key remains pressed in the old window. |
| Display | Switch colors, copy LCD, save a screenshot, restart the primary window | The clipboard follows the palette. The saved grayscale frame remains 256 × 128. |
| State | Pause, save state, advance, restore with the original inputs, fork, single-step the fork | Original LCD and PC return. The parent slot count stays unchanged when stepping the fork. |
| Debugger | Capture data accesses briefly, pause, select a RAM transfer and follow the instruction and memory | The instruction view uses the recorded ARM/Thumb state. Memory highlights the addressed byte. Guest time remains frozen. |
| Storage | From HOME, browse Programs, open source, find text, import a disposable copy with a fresh name, then retry that name | A verified copy appears once. The duplicate fails without replacing the session. |
| Persistence | Shift, release, ON/C, wait for shutdown, export virtual NAND and boot the exported image | Compare the Program source byte for byte. Original host input hashes must remain unchanged. |

## Repeat the guest storage test

For a compatible Rev 17818 Hynix backup the following check runs entirely
on disposable virtual media. Allow space for a machine state and an exported NAND.
A saved HOME state matching the input can be supplied with `--restore-state`.
Use `--expected-lcd` with a known digest to test an exact frame. Without
that option the tool reports the digest and makes no claim about its content.

```sh
PYTHONPATH=python python3 share/aspem/tools/stock_acceptance.py \
    --exe bin/aspem-cli --nand /path/to/Rev17818.bin --ocrom /path/to/ocrom.bin \
    --cold-readback
```

A successful check prints `"cold_readback": true` and `"inputs_unchanged": true`.
The new process reopens the exported NAND without restoring a snapshot.
For the actual scope tested see [stock validation](STOCK-VALIDATION.md).
Run the following on an empty Rev 17818 HOME state with no Program named TEST7.
It checks modifiers, verifies the source through the guest, steps to four
different statements, compares two locals and reads A through both memory
and HID. It does not save changes back to the input NAND.

```sh
PYTHONPATH=python python3 share/aspem/tools/stock_debugger.py \
    --exe bin/aspem-cli --nand /path/to/Rev17818.bin --ocrom /path/to/ocrom.bin \
    --restore-state /path/to/home.aspstate
```

## Exercise the original Function app

From a HOME state with Function active and F1 empty, repeat this sequence
on an independent session. The tool creates a new directory for four LCD
captures. It leaves the starting state on disk unchanged.

```sh
PYTHONPATH=python python3 share/aspem/tools/stock_function.py \
    --exe bin/aspem-cli --nand /path/to/Rev17818.bin --ocrom /path/to/ocrom.bin \
    --restore-state /path/to/home.aspstate --output function-frames
```

Check that the original Plot view shows the parabola for X squared and
Num shows 0.01 at X = 0.1 and 0.04 at X = 0.2 for a table step of 0.1.
The optional `--check-reference` compares four exact grayscale frames
for the specific Chinese Rev 17818 test state. Different zoom, grid, language,
table settings or history will affect those digests.
