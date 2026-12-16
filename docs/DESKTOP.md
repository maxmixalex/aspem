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

Use **Ctrl+Shift+L → Add current** to keep this configuration under a name.
The library remembers absolute paths and settings. Forget removes a
reference only. Clearing the recent list leaves the named library intact.
When opening another entry, an empty window is reused and a loaded one
stays open alongside the new machine. Missing inputs are identified in
the detail panel. Use **Ctrl+N** for an empty window and **View → Window** to
switch instances. Up to three windows can coexist, including forks.

## Run and inspect

Wait for the original application library to finish starting, then press
**Home**. A visible splash or application list can appear before input
is accepted. Enter `2 + 3` and press **Enter**. Escape is ON/C, Alt is
ALPHA, Shift is SHIFT, F1–F6 select the soft keys. Mouse and keyboard
can hold the same key independently.

| Command | Effect |
| --- | --- |
| Ctrl+P | Toggle run and pause |
| Ctrl+R | Cold restart with the current virtual NAND |
| Ctrl+T | Step one slot, ignoring stops for this step |
| Emulation → Target speed | 25–400% of the nominal slot budget, limited by host performance |
| View → LCD colors | Classic, grayscale, night or a custom pair of colors |
| Ctrl+Shift+C | Copy the current tinted 256 × 128 display |
| Tools → Save LCD image | Original grayscale pixels in a new PNG file |
| Storage and connectivity → Hardware → Battery ADC | Set the raw 12-bit model input |
| View → Layouts → Developer workbench | CPU, memory, translation, device fields, disassembly and trace docks |
| Ctrl+Shift+N | Create a paused independent copy including debug settings |
| Ctrl+S / Ctrl+L | Save or restore a private machine state |
| Ctrl+Shift+S | Export the current virtual NAND |
| Ctrl+Shift+I | Import a Program source file |
| Ctrl+, / Ctrl+W | Preferences / close window |
| F11 | Toggle fullscreen, restoring the previous maximized or normal mode |

**View → Layouts** offers Calculator, Developer workbench and Program
debugger. Each keeps its own dock arrangement. Use **Separate LCD and
keypad** to move the LCD independently, including onto another screen.
Closing the separate screen rejoins the calculator. The combined case,
LCD and keypad each retain their own 0°, 90°, 180° or 270° rotation.
F7, F8 and End are alternate SHIFT, ALPHA and ON/C keys.

Drop a single local backup on the window to prefill the launch dialog.
Check the NAND profile and matching OCROM before opening. Drop a matching
`.aspstate` on a loaded calculator to restore it. **Emulation → New
calculator from current NAND** cold-boots a second independent window.
Unsaved variables that exist only in RAM require a running-state clone.

**Tools → Record LCD GIF** captures the tinted matrix at 100 ms intervals.
Select Stop recording to finish. Recording also finishes when changing
machines, closing the window or reaching the 64 MiB buffer threshold.
Screenshots, states and recordings always require new output paths.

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
**Storage and connectivity → Browse calculator objects**, filter by name, type or index,
then double-click a Program. Ctrl+F finds text. **Export Program source**
writes the exact bytes of the selected original. **New Program** opens
a blank editor. Enter a fresh name of one to eight ASCII letters and digits
starting with an uppercase letter. Letters must be uppercase.

**Import as new Program** uses the stock OS on a separate native fork.
The replacement session is adopted only after directory and source readback.
The original stays available on error and the editor keeps the draft.
Unchanged text keeps its exact bytes. Edited text uses LF line endings and
UTF-16LE without BOM, up to 16 KiB. Use **Export object** for a raw binary copy of a catalog payload.

Use **Shift**, release it, then **ON/C** for normal guest shutdown before
exporting NAND or cold restarting. Save an entire machine state to retain
work in RAM. Closing a window discards unsaved virtual changes.

## Work with the stock interpreter

Open **Debug → HP Programs** and **System variables** or add `--programs`
to the launch command. On Rev 17818 start at an empty HOME input line,
disconnect USB and turn off the Shift and Alpha indicators. Enter an
exported zero-argument function name and choose **Run** or **Debug**.
The desktop types the command through the key matrix. Cancel stops further
keys and leaves any text already entered on the guest. CPU breakpoints
and watchpoints also interrupt input.

For example, import the following source as TEST7 in a disposable session.

```
EXPORT TEST7()
BEGIN
LOCAL X,Y;
X:=12;
Y:=X+4;
X:=Y+1;
RETURN X;
END;
```

Choose **Debug**, then run to statement 5. The LCD should show RETURN X,
with local X equal to 17 and Y equal to 16. **F2 Step** executes the return.
**F3 Variables** uses the guest variable browser and **F4 Stop** exits
this firmware's debugger. The active frame reports a statement ordinal,
starting at one. Straight-line functions with one statement per line can
also show the source selection. Resolve modal guest prompts on the keypad.
Run-to-statement performs up to 128 steps and stops on function change or exit.

The variable dock distinguishes the function scope from HOME. Double-click
a HOME variable, enter a signed integer with up to twelve digits and use
**Store** on an empty HOME line. Double-click a physical address to inspect
it while paused. A zero constant may be shared among several locals.
Preparing values and viewing the table never writes guest RAM directly.

## Display references

The built-in faceplate follows the [39gII photographs and LCD detail](https://www.keesvandersanden.nl/calculators/hp39gii.php)
and the [HP User's Guide](https://literature.hpcalc.org/official/hp39gii-ug-en.pdf).
The direction keys share a circular pad with independent hit regions.
The status glass occupies the eight controller rows above the matrix.
The byte-mode pattern is documented by the [ExistOS LCD driver](https://github.com/ExistOS-Team/ExistOS-For-HP39GII/blob/d5ba5f47cab8de795582863372860bfa0cc2a42b/OSLoader/drivers/display/stmp_lcdif.c).
The packed-mode mapping uses the stock panel writes. Ghost segments
show molded positions, while dark segments track guest state. Copy LCD
and raw PNG capture retain the original matrix extents.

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

## Reuse a workspace

Choose **View → Layouts → Manage layouts… → Save current…**. Enter a unique
name and choose it later under **Saved layouts**. The gallery remembers up
to 32 arrangements, including floating docks, LCD separation, rotations and
the normal window size. Switching arrangements retains the current
maximized or fullscreen mode. Thumbnails show panel geometry only.

**File → Preferences → Keyboard shortcuts…** lists all 51 keys.
Assign an unused single host key to a calculator key and confirm both dialogs.
Reset removes the additional bindings. The standard keys stay available.
The speed and language preferences are remembered for the next launch.
Layout and key preferences use local Qt settings and do not change state files.

The segment artwork follows the symbol table and keyboard diagram in
[HP 39gII User Guide, edition 2, pp. 3–4](https://www.hpcc.org/calculators/hp39gii/HP_39gII_User_Guide_EN_NW249-90001_Edition_2.pdf#page=13).
The display matrix and physical status segments are kept separate.

The desktop also accepts a positional NAND path and the same explicit
Rev 17818 preset as the CLI. Add `--split-display` to launch with a
separate LCD.

```sh
aspem-qt Rev17818.bin --ocrom ocrom.bin --rev17818 --programs
```

## ARM workbench

**Debug → Call stack**, **Frozen values** and **Editable registers**
pause the calculator and open three pages in the same window. Changes
apply immediately. Close it and use Ctrl+T or Ctrl+P to continue.

- Turn on capture before running the code of interest. Reopen Call stack
  while stopped to inspect the newest calls first. Each row gives the
  instruction set, call site, observed destination and return address.
  Turning capture off preserves the display. A new recording starts empty.
- Enter a register such as `R1` or a physical target such as
  `M16@0x40001000`, then a decimal or 0x-prefixed value. Select a row to
  edit or remove it. Remove all freezes before stock storage transfers.
- Select a GPIO output latch (DOUT), direction (DOE) or interrupt mask
  (IRQEN) to edit its 32-bit value. Disconnect virtual USB first. Compare
  the readback with the requested value because the chip masks reserved bits.
  DOUT shows the output latch. Input levels remain visible under PINCTRL.
