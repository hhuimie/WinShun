# 自动直达延迟：搜狗与豆包输入路径排查

更新：2026-11-30。静态分析的源码基线：`4bf6539499505b4fffdcdbec32de6d539c9e7ae8`，分支 `fix/letter-jump-ime-composition`。

## 当前结论与证据等级

第一轮修复在用户本机仍无效。用户新增对照：搜狗失败，豆包正常；搜狗输入的字母只显示在候选框，豆包在输入框显示预编辑字母。此为用户实测反馈，本轮没有代替用户复现。

**已定位到一个可以解释该差异的上游输入可见性缺口：自动直达控制器依赖字段收到的 Qt 按键或字段组字状态，而原生输入法已经接管按键、显示候选时，这两者不保证已经到达字段。** 这不是搜狗当前运行时命中分支的最终证明；具体消息顺序仍待真实追踪。不能仅凭输入框无字就断言完全没有 QInputMethodEvent。

用户已明确复现目标为**主搜索框**，并授权推送个人 fork、云端编译以供本人试用。诊断提交 `4280d0994510c6d56994ac3c14d3245544c0179d` 已通过云端构建与相关测试，安装包和便携诊断交付均已校验（第 8 节）。没有安装本地工具链、启动测试副本、切换输入法或退出/替换用户实例。下文静态证据的旧行号以所列源码基线为准。

## 1. 自动直达的实际取消入口

- [NumberHints.qml:148](../../../src/app/qml/NumberHints.qml#L148)：`press(event)` 在收到非 Shift/Ctrl/Alt/Meta 按键时调用 `cancelOpen()`。
- [NumberHints.qml:211](../../../src/app/qml/NumberHints.qml#L211)：字段组字状态变真时取消。
- [Main.qml:941](../../../src/app/qml/Main.qml#L941)、[ClipboardPage.qml:594](../../../src/app/qml/ClipboardPage.qml#L594)、[DialogBarWindow.qml:248](../../../src/app/qml/DialogBarWindow.qml#L248)：各窗口通过自己的 QML 按键处理调用 `press()`。
- [Main.qml:653](../../../src/app/qml/Main.qml#L653)、[ClipboardPage.qml:197](../../../src/app/qml/ClipboardPage.qml#L197)、[DialogBarWindow.qml:164](../../../src/app/qml/DialogBarWindow.qml#L164)：第一轮改为读取字段的 `inputMethodComposing`。
- [NumberHints.qml:104](../../../src/app/qml/NumberHints.qml#L104)：取消会停表并清除 `openPending`；[第 113 行](../../../src/app/qml/NumberHints.qml#L113)的到期判断不查询原生 IME。

`openPending` 只在 `opened()` 重新设置。单纯停止输入、清空文本、组字结束、结果行数更新或 `presented()` 重复调用不会自行重置为 true。若日志显示先取消又进入直达，应优先查是否重新调用了 `opened()`；主搜索框由 [Main.qml:1290](../../../src/app/qml/Main.qml#L1290) 的 `onShown` 调用它。

## 2. 对齐 Qt 6.12.1 的上游实现

[测试工作流:30](../../../.github/workflows/windows-letter-jump-ime.yml#L30)固定使用 Qt 6.12.1。本轮通过 agent-reach 的 GitHub/gh 后端只读取得官方 `v6.12.1` 源码，没有将上游源码落地到文件或执行上游代码，也没有安装 Qt。

| 边界 | 已核对的源码事实 | 对本问题的含义 |
|---|---|---|
| Windows 键 → Qt 按键 | [qwindowskeymapper.cpp:1027](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowskeymapper.cpp#L1027) 遇 `VK_PROCESSKEY` 直接返回 true | 这类键不会继续正常转换为字段/QML 所见的按键；只加 QML Keys 判断不足 |
| 原生开始组字 | [qwindowsinputcontext.cpp:412](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowsinputcontext.cpp#L412) 调 `startContextComposition()`；[第 429 行](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowsinputcontext.cpp#L429)置原生 `isComposing=true`，更新光标与查询 | 开始组字本身没有直接给字段发送一个表示组字开始的 QInputMethodEvent |
| 原生组字内容 → 字段 | [qwindowsinputcontext.cpp:480](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowsinputcontext.cpp#L480)的 `composition()` 根据目标/上下文/lParam 检查及 GCS 标志构造事件，[第 523 行](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowsinputcontext.cpp#L523)才发送到字段 | 必须区分 START、COMPOSITION 及其标志、候选通知和字段真正收到的事件，不能把它们视为同一个信号 |
| 字段组字布尔值 | [qquicktextinput.cpp:2855](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/items/qquicktextinput.cpp#L2855)返回字段自己的 `hasImState`；[第 3672 行](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/items/qquicktextinput.cpp#L3672)由 preedit 非空、Cursor 或 TextFormat 属性置真 | `inputMethodComposing` 比字符串非空覆盖更广，但它不是原生上下文 isComposing 的直接镜像，也不是候选窗口可见性 |

与用户反馈相容、尚待实测确认的时序：

```mermaid
flowchart TD
    A[用户在等待期内输入] --> B[输入法接管按键并显示候选]
    B --> C[若键成为 VK_PROCESSKEY：Qt 不派普通按键]
    B --> D[若尚未向字段提供组字内容或标记：字段 composing 仍为 false]
    C --> E[QML 按键取消没有触发]
    D --> F[字段组字取消没有触发]
    E --> G[openPending 继续存活]
    F --> G
    G --> H[到期 jumping=true]
    H --> I[输入框 readOnly=true，IME 接收能力被关闭]
```

豆包的框内预编辑能提供字段组字信号，与正常取消相符；搜狗只在候选窗口显示时，不能再把框内状态当作“用户尚未输入”的依据。并未证明搜狗没有其他可用的原生/TSF 通知。

## 3. 候选框消失可能是到期后的结果

- 主搜索框：[Main.qml:1578](../../../src/app/qml/Main.qml#L1578) 将 `jumping || picking` 绑定给 `keysOnly`；[SearchBar.qml:359](../../../src/app/qml/SearchBar.qml#L359) 将它绑定给 `readOnly`。剪贴板与对话框栏也由 `jumping` 控制只读，见 [ClipboardPage.qml:961](../../../src/app/qml/ClipboardPage.qml#L961)、[DialogBarWindow.qml:427](../../../src/app/qml/DialogBarWindow.qml#L427)。
- [qquicktextinput.cpp:722](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/items/qquicktextinput.cpp#L722) 的 `setReadOnly(true)` 清除 `ItemAcceptsInputMethod` 并更新 `ImEnabled`。
- [qwindowsinputcontext.cpp:254](https://github.com/qt/qtbase/blob/v6.12.1/src/plugins/platforms/windows/qwindowsinputcontext.cpp#L254) 根据输入接收能力启停 IME；禁用分支会 `ImmAssociateContext(hwnd, nullptr)`。

因此应观测“到期 → jumping → readOnly/ImEnabled → 候选关闭”还是相反顺序。尚未获得搜狗实际关闭原因，不能把候选消失本身当作用户已取消输入。

## 4. 已有原生观测设施及其限制

1. [ShellContextMenu.cpp:42](../../../src/app/platform/ShellContextMenu.cpp#L42) 已在窗口子类中处理 `WM_KEYDOWN/WM_SYSKEYDOWN`，并按扫描码还原 `VK_PROCESSKEY`，现供菜单判键使用；不调用 `cancelOpen()`。主搜索窗口在 [App.cpp:1576](../../../src/app/App.cpp#L1576) 安装此观察。
2. [InputMode.cpp:182](../../../src/app/platform/InputMode.cpp#L182) 的 `InputModeWatch` 观察原生按键；[App.cpp:1577](../../../src/app/App.cpp#L1577) 只将其用户输入回调接到 `disarmLettersGuard()`，没有连接自动直达。这是“打开时切英文”的另一个守卫，不能混为本问题的取消状态。
3. [TypeToSearch.cpp:957](../../../src/app/platform/TypeToSearch.cpp#L957) 的 `LauncherKeysWatch` 已记录首键、`VK_PROCESSKEY`、原生 START、候选打开/更新时间；[TypeToSearch.h:252](../../../src/app/platform/TypeToSearch.h#L252)也明确描述独立候选窗口可能直到选词才给字段内容。
4. 此记录器在 [App.cpp:4113](../../../src/app/App.cpp#L4113) 的打字唤起交接路径启动，观察期固定 [500 ms](../../../src/app/App.cpp#L1680)，最终写 `typing-handoff`。不能认为普通热键打开、剪贴板或对话框栏已受它覆盖；也不能以没有此日志证明没有组字。
5. 无焦点路由是另一条路径：[KeyRouter.cpp:665](../../../src/app/platform/KeyRouter.cpp#L665) 若后续钩子吞键，计 `OtherHook` 后返回，只有成功路由才在第 673 行回调给界面。不能在未确认 `active/keysRouted` 前把这条分支认作本机搜狗路径。
6. [KeyListener.cpp:433](../../../src/app/platform/KeyListener.cpp#L433) 已有 Raw Input，但目前用于双击触发/拖放/按键状态等，不向直达等待提供“本次输入活动”通知；不能仅因它存在就认为等待已经有原生输入兜底。

普通获焦点的启动器、剪贴板和对话框栏主要走原生 IME → Qt/QML；`KeyRouter` 只覆盖需要无焦点转发的场景，不能作为统一修复入口。另有两处诊断必须覆盖：

- [ClipboardPage.qml:585](../../../src/app/qml/ClipboardPage.qml#L585) 在 active 且 preedit 非空时会提前返回，位置早于 `press()`。应同时记录 `handleKey()` 入口，避免把“没有进入 press”误报为“没有收到 Qt 键”。
- 剪贴板 UIAccess 独立显示时，[App.cpp:7331](../../../src/app/App.cpp#L7331) → [ClipboardDisplay.cpp:435](../../../src/app/ClipboardDisplay.cpp#L435) → [ClipboardDisplayReplica.cpp:337](../../../src/app/ClipboardDisplayReplica.cpp#L337) 才是路由键进入实际字段的链路。[App.cpp:7900](../../../src/app/App.cpp#L7900) 已取消隐藏源窗的直达等待；[ClipboardDisplayReplica.cpp:392](../../../src/app/ClipboardDisplayReplica.cpp#L392) 为显示副本启动 presentation。诊断须含进程角色，不能只盯主进程里那个已取消的计时器。

## 5. 下一轮最小实测闭环

先补诊断，保持行为不变。复用窗口原生消息观测方式与现有 diagnostics，不新增常驻低级键盘钩子；仅在独立测试副本、独立 `--profile`、明确诊断开关下启用。构建仍走 fork CI；外部推送前遵守仓库确认规则。

每次打开关联同一 `openingId` 与单调时钟，至少关联以下记录：

| 层 | 记录字段 |
|---|---|
| 窗口/焦点 | 面板类型、窗口/字段标识、active、activeFocus、Qt focusObject、keysRouted、目标窗口是否本面板 |
| 原生输入 | 非修饰键按下类别、是否 VK_PROCESSKEY、消息时间；IME START/COMPOSITION/END、COMPOSITION 标志；候选 OPEN/CHANGE/CLOSE 通知 |
| 字段事件 | 是否收到 QEvent::KeyPress；QInputMethodEvent 的 preedit/commit 长度及属性类型；事件处理前后 composing |
| 自动直达 | opened/presented/press/cancelOpen/到期事件；openPending/composing/jumping/readOnly；取消原因；是否发生新的 opened |
| 另一输入法守卫 | 实际执行 inputModeApplied 时的 wasPending/guard/retries/changed 及既有 before/after open/native/fullShape 结果，不额外读取或修改输入法状态 |

不记录具体字母、搜索词、候选内容或提交正文；不直接把 Qt 原生 debug 全量写入日志（上游部分 debug 会输出提交内容）。只观察目标测试面板本次打开的短窗口，不采集系统其他窗口的按键内容。

判定规则：

- 原生键/候选/开始组字早于截止，字段既无按键又无有效组字，openPending 一直为真：确认上游取消桥接缺失。再选择实际可靠的原生输入信号接入一次性取消。
- 字段已报告组字但 composing 未传给当前 hints：查焦点/字段选择/绑定。
- 已有 cancelOpen，随后又 opened：查显示信号重入，不在 IME 层补特判。
- 候选关闭早于 jumping/readOnly：追查焦点变化或另一个输入法守卫，不能把只读切换当作已证实原因。
- 桌面候选存在但目标 HWND 没收到对应原生消息：先核实实际焦点、输入服务及原生/TSF 路径，再决定是否需要其他观察面；不承诺每个 IME 都发送同一组消息。

验收使用搜狗/豆包在同一面板、相同延迟下对照：等待内开始组字，超过截止仍可编辑/选词；清空或取消候选后本次不重启；关闭重开后未输入仍正常自动直达。覆盖用户实际触发面板，并检查另外两个共享入口。旧回归保留，但新增测试须覆盖确认后的原生边界，不能再次只向字段直接发送合成组字事件。

## 6. 本轮验证与未完成项

- 诊断源码、测试、构建登记及初版文档已提交并推送为 `4280d099`，云端产物 SOURCE_COMMIT 与之匹配。交接文件位于仓库外，已同步进展。
- 核对应用源码、原有探针与官方 Qt 6.12.1 分支。新增诊断通过独立静态审查；修正了输入热路径写盘、开窗观测起点偏晚与后台队列无界三处诊断风险。
- 本地轻量检查通过：跟踪文件 git diff --check；新增文件 UTF-8/行尾空白检查；共享 NumberHints 去除诊断新增后与 HEAD 逐字比对一致；工作流 YAML 及四段 PowerShell 解析、相关测试选择检查。
- 新增 `tst_launcherinputtrace` 已由云端实际编译、moc、链接并执行通过（2.64 秒），8/8 相关 CTest 全部通过。512 条边界测试通过；15 秒真实 timeout 未加入测试。真实搜狗仍待人工对照，本地未安装 Qt/CMake/VS2022。
- 已知默认/仓库内位置未找到可用的当前诊断目录。进程身份查询中 CIM 返回拒绝访问，普通进程枚举未提供匹配程序；本轮未提升权限或反复尝试附加。不能据此断言用户没有运行程序。
- 复现面板已确认是主搜索框。仍缺：实际使用的 WinShun 完整路径/SHA256、搜狗/豆包版本及故障当次原生消息和 QML 时序。第一轮产物身份和运行实例身份不能混用。
- 本轮完成诊断源码、云端编译/相关测试/打包及本地产物校验；**尚未完成真实搜狗故障闭环或第二轮修复验收**。

## 7. 已准备的主搜索框诊断改动

[LauncherInputTrace.h](../../../src/app/LauncherInputTrace.h) / [实现](../../../src/app/LauncherInputTrace.cpp) 通过 App 的 createWindow/showLauncher 接入；没有改变自动直达的取消规则。显式 `WINSHUN_IME_TRACE=1` 且命令行含非空 `--profile` 才挂接。主搜索框显示/激活前开始同一 opening，QML opened/presented/press/cancelOpen/timerTriggered/entered/closed 标记沿用该 opening；字段属性通知和原生消息原样放行。

观察窗口最多 15 秒、512 条，关闭/隐藏时提前结束。输入路径仅做有界内存采样；后台最多写一个批次，繁忙时丢新批次并在下一批首条报告 droppedBatches。readOnly/composing 的变化随快照记录，内容仅保存长度与属性类型。`input-mode-applied` 用应用已经算出的切换前后布尔值区分英文守卫；原生还观察 WM_IME_SETCONTEXT。

[tst_launcherinputtrace.cpp](../../../tests/tst_launcherinputtrace.cpp) 使用隐藏窗口、真实 TextInput/NumberHints 和临时 diagnostics；用 SendMessageW 发送测试窗口自己的 START/PROCESSKEY 消息。测试不是驱动系统输入法，验证的是观察器能看见 QML 所看不见的边界、不会取消原有等待、不会记录正文。测试已加入 [CTest 登记](../../../tests/CMakeLists.txt) 和现有 [fork 工作流](../../../.github/workflows/windows-letter-jump-ime.yml) 的相关测试集合。

本次云端已执行的工作流包含该最小集合及第一轮相关回归；单独验证诊断的命令为：

```powershell
./scripts/build.ps1 -QtDir $qtDir -BuildDir build/ime-ci -Tests '^tst_(launcherinputtrace|numberhints|letterjumpopen)$'
```

诊断副本已准备，下面由用户进行人工对照；agent 未执行这些步骤：

1. `--profile` 只隔离配置和数据；[main.cpp](../../../src/app/main.cpp#L420) 使用固定单实例锁 `Local\WinShun.Instance`，不能与旧实例共存。请用户自行从托盘退出旧版本后，再在新目录启动便携诊断副本，显式指定独立 profile，并预置 `[Launcher] ExplorerMenu=false`、`UriProtocol=false` 和关闭全局双击/热键。启动入口发现已有 WinShun.exe 时只提示并退出，不调用其命令或结束进程；不要覆盖旧目录或复制用户 data。
2. 对测试副本进程设置 `WINSHUN_IME_TRACE=1`，显式带 `--profile <独立目录>` 启动。诊断环境变量只用于这次启动，不写用户/系统环境。设置主搜索框字母直达/打开即直达/延迟 500ms；保证有可直达的结果行。
3. 分别用搜狗与豆包，在等待内开始组字且先不选词，等超过截止；记录是否仍被打断。再试选词后清空、取消候选，以及关闭重开不输入。输入法“打开时切英文”设置先与原复现条件一致，避免改变对照条件。
4. 每次对照后收起测试主搜索框并等待后台写完；只取该独立 profile 的 diagnostics。按 openingId/seq/us 复原事件顺序，不能用批次写盘的顶层 time 推断输入顺序。`trace-limit/trace-timeout/droppedBatches` 非零或缺少正常边界时标为观测不完整。
5. 若键/候选早于截止、字段未收到有效组字且 pending 一直存活，再实现针对实际可用原生信号的一次性取消，并加对应回归；不提前将该诊断副本称为修复版。

## 8. 云端构建与试用产物

- [Actions 46354424987](https://github.com/hhuimie/WinShun/actions/runs/46354424987)：success，head 4280d0994510c6d56994ac3c14d3245544c0179d。
- 原生诊断 QtTest 实际编译/链接/运行通过；8/8 相关 CTest 通过，75/75 生产窗口探针通过。旧绑定红灯对照按工作流预期失败，该阶段最终成功。
- 安装器隔离验证 6/6 通过（独立 AppId，不等于用户本机升级），普通/离线/便携/OCR 四类产物已生成。
- 本地校验四包 SHA256、SOURCE_COMMIT、exe MZ 和 ZIP CRC；诊断重打包再次逐项比较，原始便携包内所有文件字节保持一致。
- 原始产物：[产物目录](../../../dist/ime-trace-4280d099/)。日志：[CI 完整日志](../../../build/ime-trace-delivery/ci-complete.log)，[交付校验 JSON](../../../build/ime-trace-delivery/delivery-verification.json)。这些构建目录按仓库规则忽略，不纳入源码提交。

| 交付 | 字节数 | SHA256 |
|---|---:|---|
| 普通安装包 | 42,945,874 | e5efc28e4958e70b8c0e4bc4c64ffb8e54f32331d633fe0c381eb0aed1c03c2f |
| 离线安装包 | 52,258,957 | 71d2b39ba9812febf289eef55aac10a68d2d71fb4ec1c2d75ecbd16cc7e9cdd5 |
| 原始便携包 | 59,921,002 | d53970f6cb366a3cea971f039ae0ebf77a6bccde38452cab8e1a0f74dde8ad1b |
| 含入口/独立配置/样例的诊断 ZIP | 58,619,429 | 224737e37ea6a220b2cb95b4d4d23599139ea193b6e2b77b9f4bc73e2f20d207 |

便携诊断 ZIP 增加 ASCII 启动命令、中文说明、独立 ime-profile（500ms 自动直达、仅索引 5 个随包样例文件）及来源提交；不修改 exe/DLL。启动门禁 PowerShell 已静态解析，配置与包结构断言通过，启动入口和真实输入法未运行。程序内部版本仍是 0.55.0，以提交和哈希区分第一轮产物。
