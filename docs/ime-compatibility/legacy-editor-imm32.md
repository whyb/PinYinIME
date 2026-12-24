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
- `IMM32 legacy editor compat: patched UTF-8 cursor mapping ...`
- `IMM32 legacy editor compat: compatibility hooks installed`
- 未匹配到特征时的 `no matching self-drawn edit control profile`，不会写入未知内存。
