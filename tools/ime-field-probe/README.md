# Independent Windows IME field probe

This standalone Qt 6.12.1 program compares an ordinary native Windows EDIT control with an undecorated Qt Quick TextInput. It does not load the WinShun App, search state, keyboard hooks, or letter-jump controller. It neither changes IME settings nor interacts with an existing WinShun instance.

## 两次对照

1. 完整解压便携包到新的可写目录，运行 `Start-Default.cmd`。两个窗口分别是原生 Windows EDIT 和裸 Qt Quick TextInput。用鼠标点入各输入框，在同一种中文输入法下键入 `nihao`，先不选词，观察拼音是否出现在框内；再选词确认能否上屏。可分别用不同输入法重复。
2. 关闭任一对照窗口，程序会一并退出并保存日志。确认两个对照窗口都已关闭后，运行 `Start-TsfPrewarm.cmd`，以相同方式重复。B 模式只额外创建并激活 TSF 线程管理器，不改控件或输入法模式；A 是 Qt 默认状态，不代表 Windows 内部完全没有 TSF。两种模式必须分进程运行。
3. 记录每种模式下原生框/Qt框是否显示框内拼音、是否能确认汉字。结果应按模式、控件和输入法对应。无需升级、退出或替换正在使用的 WinShun。

Logs are stored in the newly created `logs/<mode>-<timestamp>` directory beside the executable. The output directory must be writable. Existing log files are never overwritten. Logs include message kinds, flags, text lengths, focus/acceptance state, Qt version, elevation, and whether input-context environment overrides are present. They do not include input text, candidates, ordinary key identities, environment values, or other applications' windows. At most 4096 events are retained, then an explicit limit marker is recorded. Close the probe to save the log.

The probe does not clear inherited Qt input-context overrides. When interpreting comparisons, use the same Windows account, permission level, and input method settings. Failure to activate TSF in B is an error, not a successful baseline test. A normal baseline does not prove that a full application uses the same focus or initialization path. The probe has a different executable identity, so application-specific IME compatibility rules are not ruled out by a successful standalone test.

## Automated checks

`WinShunImeProbe.exe --self-test --output <new-directory>` creates only hidden test windows and sends synthetic events to its own controls. Add `--tsf-prewarm` for the second mode. No system input is injected. Results are written to `self-test.json`; a passing self-test validates the fixture and metadata-only logging, not compatibility with a real IME.

## Build

Run `./tools/ime-field-probe/build.ps1 -QtDir <Qt-6.12.1-msvc2022-x64>` from PowerShell on a configured Windows build machine. The script builds this standalone target, runs its two relevant tests, deploys Qt, verifies both modes from the deployed directory, and creates a portable ZIP with source identity and hashes. No installer or release is published.
