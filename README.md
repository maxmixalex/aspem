# Aspem

Aspem is an independent, open-source full-system emulator for the HP 39gII graphing calculator, derived from [EmuGII](https://github.com/ExistOS-Team/EmuGII) and powered by [QEMU](https://github.com/qemu/qemu).

Aspem 是面向 HP 39gII 图形计算器的独立整机模拟器。当前处于上游迁移后的早期开发阶段，目标是准确模拟真实硬件并运行用户合法持有的原厂固件。当前源码不代表已完成原厂 OS 启动或实体机刷写验证。

## Scope / 范围

- SigmaTel STMP3770, ARM926EJ-S, 512 KiB SRAM; LCD, keypad, DMA, interrupt controller, NAND, RTC and other peripherals.
- QEMU machine identifier remains `stmp3770` for compatibility with research tooling.
- No guest OS, boot ROM, private NAND dump or prebuilt firmware is shipped. All guest media must be explicitly supplied.
- The original EmuGII history and hardware-model provenance are retained. The upstream source baseline is `c1d2400d5bf5b6b5868792f61bdf2fe25be5dc99`; QEMU is pinned by the gitlink. Unrelated guest fixtures and duplicated QEMU test assets have been removed from the current tree.
- Original-OS support, full cold boot, physical ECC, USB interoperability, and a dedicated desktop UI are development goals, not release claims.

## Build / 构建

```sh
git clone https://github.com/maxmixalex/aspem.git
cd aspem
git submodule update --init ThirdParty/qemu
python -m pip install --upgrade 'pip>=25.1'
python -m pip install --group dev
python build.py build
python build.py package
```

QEMU's build dependencies are described in its [build documentation](https://www.qemu.org/docs/master/devel/build-system.html). Install a C/C++ compiler, Git, patch, Ninja, pkg-config, GLib and Pixman. On Windows use MSYS2/MINGW64 and its matching compiler/runtime; set `ASPEM_BASH` (or `MSYS2_BASH`) if automatic shell detection fails. Linux uses native bash. macOS and Windows packaging still require dedicated validation. Optional `--jobs N` limits Ninja parallelism; `--debug` selects a debug build. Use `--gui` to enable the QEMU GTK backend.

The build uses an independent checkout in `build/qemu`, overlays `src/`, applies `patches/`, and builds the ARM system target. Do not edit the pinned submodule or generated sources. Packaging produces `build/Aspem/Aspem` (Windows: `Aspem.exe` plus `bin/` runtime and DLLs), without guest media.

## Run / 运行

Use an explicitly supplied raw SRAM firmware or bare-metal test, or an SB image where supported:

```sh
build/qemu/build/qemu-system-arm -M stmp3770 -bios /path/to/firmware.bin -nographic
```

For NAND, create a disposable working copy of your own image before use. The model can modify and extend the attached NAND file. It does not automatically search for ROM or Flash files beside the executable.

```sh
cp /path/to/owned-nand.bin working-nand.bin
build/qemu/build/qemu-system-arm -M stmp3770 \
  -drive if=none,format=raw,file=working-nand.bin -nographic
```

These are development interfaces, not an original-firmware import wizard. Real NAND dump layouts may require conversion and are not assumed compatible with the model.

## Development / 开发

- `src/`: STMP3770 devices, headers and Windows launcher.
- `patches/`: QEMU build-system and integration patches.
- `tests/baremetal/`: synthetic ARM test programs.
- `tests/stmp3770_contract/`: register, interrupt, and hardware-contract qtests.
- `tests/unit/`: host build and packaging tests.
- `tools/`: ROM analysis tools (use only with authorized input).
- `ThirdParty/qemu/`: pinned upstream dependency, maintained separately.

```sh
python -m pytest tests/unit -q
python -m pytest tests/stmp3770_contract --collect-only
python build.py baremetal   # requires arm-none-eabi-gcc
python build.py test        # builds QEMU and executes peripheral contracts
```

See [tests/README.md](tests/README.md) for test details and [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) for the common Python development commands.

## 硬件模型

| 区域 | 当前模型 |
|------|----------|
| CPU/board | ARM926EJ-S，HP 39gII machine，Boot ROM 风格 UART 初始化 |
| Memory | 512 KiB SRAM，16 KiB DFLPT RAM，可选外部 DRAM 映射 |
| ICOLL | 64 路中断输入，IRQ/FIQ 输出到 ARM CPU |
| CLKCTRL | 固件使用的 PLL、分频、门控复位行为 |
| DIGCTL | Chip ID、版本/复位相关寄存器、HCLK 风格计数器 |
| POWER | 电池/VDD/Core voltage 状态与 power-speed 寄存器 |
| PINCTRL/GPIO | GPIO bank 与 HP39GII 键盘矩阵注入 |
| TIMROT | 4 路 timer 与最小 rotary decoder 寄存器行为 |
| RTC | tick/alarm 行为与 watchdog reset request |
| OCOTP | 固件读取所需的 shadow/readout 寄存器 |
| APBH/APBX DMA | 链表 descriptor、PIO word、经外设 handler 的数据搬运 |
| GPMI NAND | raw NAND 后端，boot/ID/read/write/erase 路径，追加 OOB 持久化 |
| BCH/ECC | GPMI ECC read 使用的 completion/status 模型 |
| LCDIF | panel command/data 路径，framebuffer/前面板 console，按键输入 |
| Audio DAC/ADC | QEMU audio voice 与 APBX DMA 连接 |
| LRADC | 固件使用的寄存器模型和固定 ADC/电压值 |
| I2C | 寄存器级 idle/probe stub |
| SSP1/SSP2 | 寄存器级 probe stub |
| PWM | 寄存器级 PWM channel stub |
| USB PHY/OTG | 寄存器级 device-mode stub；当前没有 host-visible USB gadget |

## 内存映射

| 地址 | 大小 | 设备 |
|------|------|------|
| `0x00000000` | 512 KiB | SRAM |
| `0x40000000` | 可选 | 显式提供 QEMU RAM 时映射的外部 DRAM |
| `0x80000000` | 8 KiB | ICOLL |
| `0x80004000` | 8 KiB | APBH DMA |
| `0x80008000` | 8 KiB | BCH/ECC |
| `0x8000C000` | 8 KiB | GPMI |
| `0x80010000` | 8 KiB | SSP1 |
| `0x80018000` | 8 KiB | PINCTRL/GPIO |
| `0x8001C000` | 8 KiB | DIGCTL |
| `0x80024000` | 8 KiB | APBX DMA |
| `0x8002C000` | 8 KiB | OCOTP |
| `0x80030000` | 8 KiB | LCDIF |
| `0x80034000` | 8 KiB | SSP2 |
| `0x80040000` | 512 B | CLKCTRL |
| `0x80044000` | 512 B | POWER |
| `0x80048000` | 8 KiB | Audio DAC |
| `0x8004C000` | 8 KiB | Audio ADC |
| `0x80050000` | 8 KiB | LRADC |
| `0x80058000` | 8 KiB | I2C |
| `0x8005C000` | 8 KiB | RTC |
| `0x80064000` | 8 KiB | PWM |
| `0x80068000` | 8 KiB | TIMROT |
| `0x8006C000` | 8 KiB | App UART |
| `0x80070000` | 8 KiB | Debug UART |
| `0x8007C000` | 8 KiB | USB PHY |
| `0x80080000` | 4 KiB | USB OTG |
| `0x800C0000` | 16 KiB | DFLPT RAM |

权威常量见 `src/include/hw/arm/stmp3770.h`。


## License / 许可证

Aspem's own code is licensed under GPL-2.0-or-later, subject to existing file-level notices. The QEMU dependency and incorporated third-party code retain their original licenses. The combined executable is distributed subject to all applicable licenses, including QEMU's GPLv2 terms. See [LICENSE](LICENSE) and [LICENSES.md](LICENSES.md).

Aspem is not affiliated with or endorsed by HP, ExistOS-Team or the QEMU project.
