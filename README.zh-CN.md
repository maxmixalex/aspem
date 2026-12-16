# Aspem

Aspem 用同一个原生内核运行 HP 39gII 原厂系统。你可以在 Qt 桌面上使用计算器，在命令行里重放按键，也可以用 Python 控制同一个会话。仓库不附带 HP 固件、NAND、OCROM 或个人数据。

[English](README.md) · [桌面指南](docs/DESKTOP.md) · [自动化接口](docs/AGENT-API.md) · [原厂验证记录](docs/STOCK-VALIDATION.md)

## 第一次打开

1. 启动 `aspem-qt`。中文系统会自动选择简中界面，其他系统可加 `--language zh_CN`。构建时需要 Qt Linguist。部分底层诊断仍为英文。
2. 按 **Ctrl+O**，选择自己的 NAND 和配套的 64 KiB OCROM。对于已验证的 Rev 17818 海力士 132 MiB 原始备份，可以点“使用 Rev 17818 海力士配置”。其他机型批次请按实际芯片选择参数。
3. 等待原厂应用链接库完成初始化，按 **Home**。如果屏幕仍在启动，稍候再按。输入 `2+3`，按 **Enter**，应看到结果 `5`。
4. 用 **Ctrl+Shift+L** 添加配置，下次可从计算器库直接打开。配置只保存路径和参数。要保留当前画面、内存和虚拟 NAND，请用 **Ctrl+S** 保存整机状态，用 **Ctrl+L** 读档。

## 日常使用

- **Ctrl+N** 打开独立窗口。“复制运行中的计算器”会从相同的运行状态开始，各自的修改互不影响。
- **Ctrl+P** 运行或暂停，**Ctrl+R** 冷重启，**Ctrl+T** 单步。可切换到开发工作台，查看 CPU、内存、外设、指令和执行追踪。
- **Ctrl+Shift+C** 复制当前配色的 LCD。在“工具”中保存原始灰度 PNG 或录制当前配色的 GIF。
- 在 HOME 断开虚拟 USB，释放按键，然后通过“存储与连接”菜单浏览对象。双击程序打开源码，按 **Ctrl+F** 查找。修改后请用新名称导入。程序名以大写字母开头，可包含大写字母和数字，最多 8 位。
- 导入成功后，先按 **Shift** 并松开，再按 **ON/C** 让原厂系统关机保存，然后再导出虚拟 NAND。原始备份始终只读。整机状态含有私有数据，请妥善保管。

开发工作台暂停后，可以在追踪窗口选中一行，点击“跳转到指令”。数据访问记录还支持“查看内存”，会选中物理地址对应的第一个字节。这里显示的是当前内存内容，历史读写值以追踪记录为准。

## 原厂程序调试

在“视图 → 布局 → 程序调试器”中直接打开三栏工作区，或在启动参数中加入 `--programs`，或在“调试”菜单打开“HP 程序”和“系统变量”。原厂 Rev 17818 的调试器会在计算器屏幕上显示当前语句。主机端同时显示源码、语句序号和变量作用域。打开程序源码可将它留在工作台中。

1. 在 HOME 清空输入行，松开修饰键，断开虚拟 USB。输入已有的无参数函数名，点击“调试”。这里通过按键发送小写 `debug` 命令。
2. 点击 **F2 单步**，或输入目标语句序号并点击“运行至语句”。序号从 1 开始。遇到输入框或菜单时，先在计算器上处理提示。**F4 停止** 退出原厂调试器。
3. 查看同名局部变量和 HOME 变量时，以“作用域”列为准。回到空白 HOME 后，可双击 A–Z 中的一行，输入最多 12 位的有符号整数并点击“存储”。请先保存重要数据。该操作会改变当前虚拟机上的变量值。
4. “查看”菜单可单独打开 LCD 监视器。面板上的左右箭头、大小写、忙碌、传输和电池来自 LCD 控制器。原始截图仍为 256 × 128，段码可以用 `display.annunciators` 单独读取。

## 验收

解压后在根目录查看 `BUILD.txt` 中的版本、提交和构建环境。[验收清单](docs/ACCEPTANCE.md) 包含两种界面、调试、整机状态和程序持久化测试。Linux 包依赖系统 Qt 6 和 OpenSSL 3。Windows x64 便携包附带运行库。

## 本地构建

需要 C17、C++20、CMake、Ninja、OpenSSL 开发包、Qt 6 Widgets 和 Python 3.11 以上版本。Debian 可安装 `qt6-base-dev` 和 `qt6-l10n-tools`。

```sh
python -m pip install --group dev
python build.py test
python build.py package
```

纯命令行构建可以加 `--headless`。单独安装 Python SDK 可运行 `python -m pip install .`，并把 `aspem-cli` 加入 PATH 或显式指定路径。

## 与 emu98 共用的操作方式

- **Ctrl+Shift+N** 克隆运行中的计算器。要从当前 NAND 独立冷启动，请用“仿真”菜单中的新建命令。**Ctrl+Shift+S** 导出虚拟 NAND。
- **F11** 进入或退出全屏。分离液晶屏和键盘后，两者可以分别旋转，关闭分离屏幕即可重新合并。**F7 / F8 / End** 对应 SHIFT、ALPHA、ON/C。
- **Ctrl+,** 打开首选项。面板内置 Jost 常规和粗体，系统菜单保留 Qt 界面字体。

下面的命令只适用于配套的 Rev 17818 海力士原始备份。把最后一个参数换成文本文件路径即可执行脚本。

```sh
aspem-cli Rev17818.bin --rev17818 --ocrom ocrom.bin --replay -
```

```text
wait 1020000000
tap home
tap 2
tap +
tap 3
tap enter
wait 50000000
shot home.pbm
snapshot-save home.aspstate
```

Python 中使用 `Calculator.rev17818("Rev17818.bin", ocrom="ocrom.bin")`。
详见 [SDK 与脚本](docs/AGENT-API.md)。

在“视图 → 布局 → 管理布局”中保存当前排列，之后可以从“已保存的布局”切换。
预览仅记录面板位置。打开“文件 → 首选项 → 键盘映射”即可为 51 个按键配置附加快捷键。
