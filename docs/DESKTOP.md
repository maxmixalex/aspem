# Aspem desktop

## Open your HP 39gII

Open **File → Open calculator** (Ctrl+O). For the tested Rev 17818
Hynix backup select **NAND image**, the raw 138,412,032-byte image,
its matching 65,536-byte OCROM, `h27u1g8f2b-cs0`, `stmp3770-ecc4`
and CHIPID `0x37b00002`. Other backups can require a different profile.
Aspem never writes through to the original files.

The same configuration can be launched from a terminal.

```sh
aspem-qt --nand Rev17818.bin --ocrom ocrom.bin \
  --nand-profile h27u1g8f2b-cs0 --nand-format stmp3770-ecc4 \
  --chip-id 0x37b00002 --language zh_CN
```

Use **Ctrl+L → Add current** to keep this configuration under a name.
The library remembers absolute paths and settings. Forget removes a
reference only. Clearing the recent list leaves the named library intact.
When opening another entry, an empty window is reused and a loaded one
stays open alongside the new machine. Missing inputs are identified in
the detail panel. Use **Ctrl+N** for an empty window and **Window** to
switch instances. Up to three windows can coexist, including forks.

## Run and inspect

Wait for the original application library to finish starting, then press
**Home**. A visible splash or application list can appear before input
is accepted. Enter `2 + 3` and press **Enter**. Escape is ON/C, Alt is
ALPHA, Shift is SHIFT, F1–F6 select the soft keys. Mouse and keyboard
can hold the same key independently.

| Command | Effect |
| --- | --- |
| Ctrl+R / Ctrl+P | Run / pause |
| Ctrl+T | Step one slot, ignoring stops for this step |
| Execution → Target speed | 25–400% of the nominal slot budget, limited by host performance |
| View → LCD colors | Classic, grayscale, night or a custom pair of colors |
| Ctrl+Shift+C | Copy the current tinted 256 × 128 display |
| File → Save LCD image | Original grayscale pixels in a new PNG file |
| Hardware → Battery ADC | Set the raw 12-bit model input |
| View → Layout → Developer workbench | CPU, memory, translation, device fields, disassembly and trace docks |
| File → Fork running state | Create a paused independent copy including debug settings |
| Ctrl+Shift+S | Save a private machine state to a new file |

Pause before inspecting memory. In **Execution trace** select **Data accesses**,
start capture, run briefly, then pause. Each line shows the slot, PC,
direction and width in bits, virtual address, physical address and value.
The last 128 retained records are shown. The overwrite count covers the
entire 1,024-record ring. Use a data watchpoint to stop at a particular access.

Pause and put the cursor on a recorded row. **Show instruction** opens
the recorded virtual PC in ARM or Thumb mode. **Show memory** on a
data-access row selects its first byte in the current 64-byte physical
memory block. Both commands inspect current state with no guest time
advance. The mapping and bytes can differ from the moment of capture.
MMIO has no backing-memory preview. Return to the live instruction
by entering `PC` with Auto and Virtual selected.

## Manage Programs

At HOME, release the keys and disconnect the virtual cable. Open
**File → Browse calculator objects**, filter by name, type or index,
then double-click a Program. Ctrl+F finds text. **Export Program source**
writes the exact bytes of the selected original. **New Program** opens
a blank editor. Enter a fresh name of one to eight ASCII letters and digits
starting with an uppercase letter. Letters must be uppercase.

**Import as new Program** uses the stock OS on a separate native fork.
The replacement session is adopted only after directory and source readback.
The original stays available on error and the editor keeps the draft.
Unchanged text keeps its exact bytes. Edited text uses LF line endings and
UTF-16LE without BOM, up to 16 KiB. The host editor cannot step through
HP Program statements or inspect live language variables.

Use **Shift**, release it, then **ON/C** for normal guest shutdown before
exporting NAND or cold restarting. Save an entire machine state to retain
work in RAM. Closing a window discards unsaved virtual changes.

## Reopen a saved experiment

Append `--restore-state run.aspstate --paused` to the original launch
arguments. Select `--developer` to show the debugger. For repeatable
offscreen captures, add `--capture-window session.png` to save a new PNG
and exit without advancing the guest. This mode leaves recent paths and
layout preferences unchanged. Keep snapshots, NAND and OCROM private.

## Packaging

Install Qt 6 Widgets and Qt Linguist (Debian packages `qt6-base-dev`
and `qt6-l10n-tools`) for English and Simplified Chinese menus. Use
`--language en`, `--language zh_CN` or the default system language.
Some low-level diagnostics and dialogs remain in English.
`python build.py package` runs the tests, stages the install tree, and
builds a CPack archive under `dist/`. Linux uses system Qt 6 and OpenSSL 3.
Windows packaging uses Qt deployment when Qt 6.5+ is available and needs
a compatible OpenSSL installation. The native core uses GNU-compatible
C extensions including 128-bit arithmetic. Use a matching x64 MinGW or
LLVM environment for Windows trials. Check the extracted binaries on the
target platform. Build the optional SDK wheel with `python -m pip wheel .`.
