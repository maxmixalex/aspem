# Aspem

Aspem 用同一个原生内核运行 HP 39gII 原厂系统。你可以在 Qt 桌面上使用计算器，在命令行里重放按键，也可以用 Python 控制同一个会话。仓库不附带 HP 固件、NAND、OCROM 或个人数据。

[English](README.md) · [桌面指南](docs/DESKTOP.md) · [自动化接口](docs/AGENT-API.md) · [原厂验证记录](docs/STOCK-VALIDATION.md)

## 第一次打开

1. 启动 `aspem-qt`。中文系统会自动选择简中界面，其他系统可加 `--language zh_CN`。构建时需要 Qt Linguist。部分底层诊断仍为英文。
2. 按 **Ctrl+O**，选择自己的 NAND 和配套的 64 KiB OCROM。对于已验证的 Rev 17818 海力士 132 MiB 原始备份，可以点“使用 Rev 17818 海力士配置”。其他机型批次请按实际芯片选择参数。
3. 等待原厂应用链接库完成初始化，按 **Home**。如果屏幕仍在启动，稍候再按。输入 `2+3`，按 **Enter**，应看到结果 `5`。
4. 用 **Ctrl+L** 添加配置，下次可从计算器库直接打开。配置只保存路径和参数。要保留当前画面、内存和虚拟 NAND，请用 **Ctrl+Shift+S** 保存整机状态。

## 日常使用

- **Ctrl+N** 打开独立窗口。“复制运行中的计算器”会从相同的运行状态开始，各自的修改互不影响。
- **Ctrl+R** 运行，**Ctrl+P** 暂停，**Ctrl+T** 单步。可切换到开发工作台，查看 CPU、内存、外设、指令和执行追踪。
- **Ctrl+Shift+C** 复制当前配色的 LCD。文件菜单中的屏幕图像保存为原始灰度 PNG。
- 在 HOME 断开虚拟 USB，释放按键，然后通过文件菜单浏览对象。双击程序打开源码，按 **Ctrl+F** 查找。修改后请用新名称导入。程序名以大写字母开头，可包含大写字母和数字，最多 8 位。
- 导入成功后，先按 **Shift** 并松开，再按 **ON/C** 让原厂系统关机保存，然后再导出虚拟 NAND。原始备份始终只读。整机状态含有私有数据，请妥善保管。

开发工作台暂停后，可以在追踪窗口选中一行，点击“跳转到指令”。数据访问记录还支持“查看内存”，会选中物理地址对应的第一个字节。这里显示的是当前内存内容，历史读写值以追踪记录为准。

## 验收

解压后在根目录查看 `BUILD.txt` 中的版本、提交和构建环境。[验收清单](docs/ACCEPTANCE.md) 包含两种界面、调试、整机状态和程序持久化测试。Linux 包依赖系统 Qt 6 和 OpenSSL 3。Windows 便携版仍待验证。

## 本地构建

需要 C17、C++20、CMake、Ninja、OpenSSL 开发包、Qt 6 Widgets 和 Python 3.11 以上版本。Debian 可安装 `qt6-base-dev` 和 `qt6-l10n-tools`。

```sh
python -m pip install --group dev
python build.py test
python build.py package
```

纯命令行构建可以加 `--headless`。单独安装 Python SDK 可运行 `python -m pip install .`，并把 `aspem-cli` 加入 PATH 或显式指定路径。

当前版本支持程序源码的查找、编辑和另存。调试器跟踪的是 ARM/Thumb 指令、异常和数据访问。HP 程序语句级断点、变量编辑、其他对象格式的完整读写以及跨平台发行验收仍在开发中。
