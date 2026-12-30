# 自绘编辑框的 IMM32 兼容记录

本文记录旧版 32 位宿主中“宿主自绘候选栏 + 本项目 IMM32 IME”无法输入中文的通用兼容方案。适用于使用标准旧版 IMM32 API，但自行绘制组合串和候选列表的程序，不绑定特定可执行文件名或模块名。

典型验证路径：

1. 启动支持窗口模式的旧版宿主，并切换到本项目 IMM32 布局；
2. 进入带有名称输入框的界面；
3. 点击可编辑输入框；
4. 输入拼音，宿主通过 `ImmGetCompositionStringA` / `ImmGetCandidateListA` 读取数据并自绘组合串和候选栏；
5. 按空格或数字键提交中文。

## 已确认的调用链

- 宿主导入 `ImmAssociateContext` / `ImmAssociateContextEx`。
- 业务模块导入 `ImmGetContext`、`ImmReleaseContext`、`ImmGetCompositionStringA`、`ImmGetCandidateListA`、`ImmGetConversionStatus`、`ImmGetOpenStatus`、`ImmNotifyIME` 等旧版 ANSI IMM32 API。
- 业务界面使用自己的消息泵（`PeekMessageA → TranslateMessage → DispatchMessageA`）。
- 宿主保存输入上下文 `savedHimc`，并通过 `ImmAssociateContext` 对当前顶层窗口启用或停用 IME。
- 宿主内部候选栏能够正确消费标准 `CANDIDATELIST`，因此不需要额外显示系统候选窗。

## 两个真实阻断点

### 1. 业务模块主动清掉编辑框的 IME 开关

旧版自绘编辑框构造完成后可能执行：

```asm
mov eax, [edi+0x1c4]          ; 编辑框对象
mov dword ptr [eax+0x204], 0  ; 关闭该控件的 IME
```

点击输入框时，控件回调再把这个字段（`+0x204`）传给业务模块的 `set_ime_active` 逻辑：

- 字段为非 0：`ImmAssociateContext(hwnd, savedHimc)`，窗口重新挂上 HIMC；
- 字段为 0：`ImmAssociateContext(hwnd, NULL)`，窗口不再有 IMM32 上下文，`TranslateMessage` 不会调用 `ImeProcessKey`。

因此，即使外部已经成功执行 `ImeInquire`、`ImeSelect(TRUE)`、`ImeSetActiveContext(TRUE)`，编辑框仍不会进入 IME。兼容层按特征定位该指令，仅在原始立即数为 0 时改为 1；不修改磁盘文件。

### 2. 自绘 UTF-8 编辑框混用字符索引和字节偏移

该编辑框以 UTF-8 存储文本，但鼠标命中测试得到的是字符索引，后续光标设置函数却按字节偏移使用它。例如“抓坑”的正确末尾字节偏移是 6，而鼠标命中路径可能写入 2；此后插入中文时 `memmove` 会从 UTF-8 字符中间开始，导致文本损坏。

兼容层将鼠标命中路径中的字符索引调用替换为一个小 relay：先调用公共的 `utf8CharacterIndexToByteOffset` 将 Unicode 字符索引转换为 UTF-8 字节偏移，再转发给宿主原始函数。转换逻辑集中在 `shared/utf_utils.h`，不依赖特定模块。

## 通用匹配方式

实现位于 `imm32/legacy_editor_compat.cpp`，核心原则是“按特征匹配、默认 no-op”：

- 首次调用兼容性检查时枚举当前进程已加载的 32 位模块，不按进程名或模块名筛选；
- 在可读段中查找唯一的编辑框标记 `PlayerNameEditBox`；
- 在代码段中同时校验对象字段加载、IME 开关写入和调用前后指令序列；
- 将特征偏移、标记字符串和 opcode 作为 profile 数据，后续可增加其他自绘编辑框配置，而无需改动匹配和补丁基础设施；
- 特征缺失、重复或无法唯一确认时不修改内存。

## 晚加载与已聚焦编辑框修复（2026-12-26）

只修改“未来构造函数”的立即数仍有一个时序限制：如果玩家先用微软拼音等其它
输入法进入局域网界面，`PlayerNameEditBox` 已经被创建，之后再按 `Win+Space`
切换到 IMM32，旧对象的 `+0x204` 仍然是 `0`。此时虽然 `ImeInquire` 已经执行，
点击输入框仍会走 `ImmAssociateContext(hwnd, NULL)`，`ImeProcessKey` 不会被调用。

兼容层现在同时处理运行中已存在的对象：

1. 从 `PlayerNameEditBox` 的唯一引用点解析宿主的按名查找控件函数，并校验其
   完整指令特征；
2. 仅当当前线程确实是本进程的前台 UI 线程时，按名称查询当前已注册的编辑框；
3. 校验对象主/次 vtable 和 `+0x204` 字段所在内存页可写，再用原子操作把已有
   对象的 IME 开关修正为 `1`；
4. 如果该编辑框在切换输入法时已经持有焦点，则在 `ImeInquire` 返回后通过线程
   定时器执行一次延迟恢复。回调会重新校验前台线程、当前 IME 文件、对象
   vtable 和焦点归属，再调用宿主自己的 `set_ime_active(1)`，由宿主重新执行
   `ImmAssociateContext(hwnd, savedHimc)`。这样避免在 IMM32 加载回调中重入
   `ImmAssociateContext`，也无需用户再次点击输入框。

因此以下三种顺序都可正常工作：

- 进入局域网前切到 IMM32，再进入局域网输入；
- 进入局域网后切到 IMM32，再点击输入框输入；
- 输入框已经聚焦并输入过英文，再切到 IMM32，直接继续输入中文。

任何一步特征校验失败、当前不是宿主 UI 线程或布局已经切走时都保持 no-op，不会
调用游戏内部函数。

## 安装版与输入切换器（2026-12-24 复盘）

本地通过 `LoadKeyboardLayout` / `ActivateKeyboardLayout` 强制激活 IME 的测试，
会掩盖安装包注册链路的问题。用户从安装包安装、覆盖安装或卸载后重装的真实
路径还需要单独满足以下条件：

1. **避免复用已经失效的低位旧式 IME 槽位。**
   `E0200804`–`E02A0804` 是 Windows 最早分配给传统 IME 的槽位。在本次
   Windows 11 26300（24H2/25H2 分支）的同一登录会话里，反复覆盖安装和手工
   调试后，低位槽位保留了无效的运行时 IMM 状态：实测 `E0200804` 的
   `ImmGetImeInfoEx` 返回 `dwProperty=0`、`fLoadFlag=1`、`ImmLoadIME=0`，
   输入切换器（Explorer/InputSwitch.dll）还可能因旧条目和重复条目崩溃；
    同一个 IME 放到 `E02B0804` 及以上时，`dwProperty=0x00080000`、
    `fLoadFlag=2`、`ImmLoadIME=1`，War3 也能正常提交中文。由于旧版曾用
    `E02D0804` 承载 `PinyinIMEIMM32.ime`，即使旧卸载器清掉了注册项，当前会话
    仍可能缓存该映射，因此新安装把首选 KLID 固定在未用过的 `E02E0804`；
    `E02D0804` 永久退出新分配池，只有在当前迁移代次且运行时验证健康时才允许
    复用。
2. **注册表写入成功不等于系统输入列表可用。**
   旧实现先扫描到空闲的 `E0200804`，调用 `InstallLayoutOrTip` 后只检查函数
   返回值；该函数实际返回 `BOOL`，且对无效 KLID 也会返回 `TRUE`，所以安装器
   会把“没有进入输入法列表”误报为成功。修复版会检查
   `HKCU\Control Panel\International\User Profile\zh-Hans-CN` 中是否真的写入
   `0804:<KLID>`，否则安装失败。
3. **同文件名重装保持 KLID 稳定；IME 文件改名时必须迁移到新 KLID。**
    Windows 会按当前登录会话缓存“KLID → IME 文件”映射。旧版使用
    `PinyinIMEIMM32.ime` 的 `E02D0804` 如果只原地改写注册表为
    `PinyinIMEIMMx86.ime`，当前会话仍可能让 `ImmGetIMEFileNameW` 返回旧文件名，
    随后 `ImmLoadIME` 失败，输入切换器也会跳过该布局。因此修复版只有同时满足
    “注册表 `Ime File` 是当前文件名”和“运行时 `ImmGetIMEFileNameW` 也是当前
    文件名”时才复用已有 KLID；否则把旧的已安装、已加载、Preload、User Profile
    和 Override 指向的 KLID 全部视为保留值，分配新的安全 KLID。新 KLID 先在
    运行时验证确实映射到 `PinyinIMEIMMx86.ime`，验证成功后才清理旧
    Preload、CTF User Profile、旧 KLID 对应的 `InputMethodOverride` 和 HKLM
    布局项；不会为新 KLID 写入 Override。新安装首选 `E02E0804`，升级迁移则
    自动避让旧 KLID。新注册还会写入迁移代次标记；旧版本即使曾把同一个 KLID
    的 `Ime File` 原地改成新名字，由于没有该标记也会强制迁移一次，之后的重装
    再稳定复用已验证的新 KLID。
4. **SysWOW64 才是 War3 实际加载的 IME 路径。**
    32 位宿主会从 `C:\Windows\SysWOW64\PinyinIMEIMMx86.ime` 加载，而不是
   `C:\Program Files\PinyinIME` 下的副本。覆盖安装的 Restart Manager 资源
   需要同时包含这个路径，并在复制前检查它是否有 `PendingFileRenameOperations`；
   否则 War3 正在运行时会出现“文件已占用/下次重启删除”的假成功。
5. **安装态资源目录不能按 32 位 `%ProgramFiles%` 猜测。**
   32 位进程中的 `%ProgramFiles%` 会解析为 `Program Files (x86)`。IMM32 组件
   必须优先读取卸载项 `InstallLocation`（64 位视图），再回退到
   `%ProgramW6432%\PinyinIME`，才能找到 OpenCC、symbols_v 和 smart candidate
   资源。
6. **安装只注册输入法条目，不改变用户当前选择的输入法。**
    安装器只通过 `InstallLayoutOrTip` 和 `Preload` 让条目进入系统输入法列表，
    并验证它确实写入 `User Profile\zh-Hans-CN`。安装器不再：
    - 把 `0804:<KLID>` 提升为 `zh-Hans-CN` 的第 1 项；
    - 为新 KLID 写入 `HKCU\Control Panel\International\User Profile\InputMethodOverride`；
    - 在安装完成页调用 `LoadKeyboardLayoutW(KLF_ACTIVATE | ...)` 切换当前会话。

    因此无论全新安装还是覆盖升级，用户当前选中的微软拼音、英文或其他输入法都
    保持不变。需要极简拼音时再由用户通过 `Win+Space` 手动选择“极简拼音输入法
    （IMM32 32位）”或 TSF 条目。
7. **安装程序自身被旧输入法注入时必须直接走重启替换。**
   替换安装启动后，旧 TSF/IMM32 组件也可能被加载进安装程序自身。此时
   Restart Manager 返回的是当前安装程序 PID；绝不能尝试结束自己，也不能进入
   “关闭占用程序”询问循环，否则安装线程会永久卡住且主窗口无法退出。修复版在
   任何终止和弹窗之前识别当前安装器、同路径安装器副本及安装器父进程链，直接
   返回 `RebootRequiredBeforeInstall`：完整新版本先部署到
   `installDir\.pending\<version>`，再通过 `MOVEFILE_DELAY_UNTIL_REBOOT` 安排
   重启替换并写入 `PendingReboot` 状态，同时更新开机任务和卸载信息。重启后
   新版词典服务会校验全部文件、重建词库并刷新 COM/TSF/IMM32 注册；安装界面
   只保留“立即重启/稍后重启”，不再询问是否强制关闭，也不会卡住安装程序。

安装器默认只注册、不选择、不切换。War3 等旧式宿主需要用户自行用 `Win+Space`
选择带“IMM32 32位”的条目；现代应用可切换到不带该后缀的 TSF 条目。若从修复前
的旧版本升级，安装器会自动迁移并卸载残留项；极少数仍被旧进程缓存的条目在
注销/重启一次后消失。

## 与现有 IMM32 实现的关系

该模块只修补宿主的输入上下文接线和 UTF-8 光标偏移，不重复实现 IME：

- 组合串、候选列表、按键翻译和标准 `HIMC` 数据仍由 `imm32/imm32_context.cpp`、`imm32/imm32_composition.cpp`、`imm32/imm32_candidate.cpp` 提供；
- IMM32 导出的 `ImeToAsciiEx`、`ImeProcessKey`、`NotifyIME` 等仍走现有 `imm32_exports.cpp`；
- 公共 UTF-8 转换放在 `shared/utf_utils.h`，供 IMM32 和测试共同使用。

## 开关与日志

设置环境变量可关闭全部兼容修补：

```text
PINYINIME_DISABLE_LEGACY_EDITOR_COMPAT=1
```

设置 `PINYINIME_IMM32_TRACE=1` 和 `PINYINIME_IMM32_LOG=<path>` 后，可记录：

- `IMM32 legacy editor compat: enabled edit-box IME flag ...`
- `IMM32 legacy editor compat: enabled existing edit-box IME flag ...`
- `IMM32 legacy editor compat: scheduled IME re-association for focused edit box ...`
- `IMM32 legacy editor compat: restored IME association for focused edit box ...`
- `IMM32 legacy editor compat: patched UTF-8 cursor mapping ...`
- `IMM32 legacy editor compat: compatibility hooks installed`
- 未匹配到特征时的 `no matching self-drawn edit control profile`，不会写入未知内存。
