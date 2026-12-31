# PinyinIME 安装、覆盖安装与卸载流程设计

本文档与当前实现保持一致。核心代码位于：

- `shared/file_operations.h`：文件替换、唯一改名、重启延迟删除原语。
- `shared/install_state.h`：格式 2 的持久事务状态与校验。
- `installer/install_transaction.h`：安装/升级事务、回滚、重启收尾和崩溃恢复。
- `installer/uninstall_flow.h`：统一卸载流程。
- `installer/security_helpers.h`、`installer/user_context.h`、`installer/shortcuts.h`、`exe/task_scheduler.h`：目录 ACL、交互用户上下文、快捷方式和计划任务。
- `exe/maintenance.h`：`PinyinIME.exe --maintenance-*` 维护入口。

## 1. 目标与边界

安装、覆盖安装、修复、重装、降级和卸载统一采用：

**部署到新版本目录 → 切换注册 → 清理旧版本**。

正常路径不结束第三方进程、不重启 `explorer.exe`、不强制重启。只有稳定路径文件连“改名再放入新文件”都无法完成时，才自动进入重启兜底。覆盖安装不调用卸载流程。

本次不改变 `settings.json` 和 `user.dict` 的已发布格式，新旧版本可以同时读取这些共享用户数据。安装器不会在切换前删除旧目录中的任何文件，因为旧进程仍可能按需读取同目录资源。

## 2. 目录布局

```text
<InstallRoot>\                             默认 %ProgramFiles%\PinyinIME
  uninstaller.exe                          固定路径，升级时唯一备份后替换
  maintenance\install-state                事务状态，仅管理员/SYSTEM 可读写
  maintenance\backups\<operation-id>\      用户数据事务备份
  maintenance\staging-<operation-id>\      管理员独占解压暂存
  versions\<version>-<buildId>\            每次安装新建，同版本重装不复用
    PinyinIME.exe
    PinyinIMEDictService.exe
    dict_compiler.exe
    PinyinIMETSF*.dll / PinyinIMEIMMx86.ime
    opencc\ cn_dicts\ en_dicts\ professional_dicts\
%ProgramData%\PinyinIME\
  settings.json, user.dict, logs\           所有版本共享
  dict\<version>-<buildId>\                本版本词库（manifest 与编译产物）
```

- `InstallLocation` 仍指向 `InstallRoot`；新增 `CurrentVersionDir` 指向当前版本目录。
- `imm32_ime.cpp`、快捷方式、图标、服务任务均通过 `CurrentVersionDir` 或自身模块目录定位资源。
- 在安装目录外运行（开发/测试）时，`runtime_paths.h` 保持旧的直接 `%ProgramData%\PinyinIME` 兼容路径；从 `versions\<id>\` 运行时自动使用 `%ProgramData%\PinyinIME\dict\<id>\`。
- 普通用户/AppContainer 保持对 `%ProgramData%\PinyinIME` 的访问；该目录不放可执行文件，也不作为安装事务的信任来源。

## 3. 最小实验结论

| 假设 | 结果 | 证据 |
|---|---|---|
| 已被加载的 DLL / `.ime` 可以在同一卷内改名，原路径随后放入新文件 | 已验证通过 | 将 `PinyinIMETSFx64.dll` 复制到临时目录并 `LoadLibraryW` 加载，随后改名并在原路径复制新文件，均成功。 |
| 修改 `InprocServer32` 后，新进程加载新 DLL，旧进程继续运行 | 已验证通过 | 临时注册 HKCU 测试 CLSID；进程 A 加载版本 1 后，将服务器 DLL 改名并把版本 2 放到原路径；进程 B 创建对象得到版本 2，进程 A 再次创建对象仍成功得到版本 1。 |
| `ImmInstallIME` 注册在 `.ime` 改名替换后仍有效 | 未在当前会话执行 | 当前会话是 Medium 完整性、未提升管理员。`ImmInstallIME` 需要写 HKLM/系统目录。实现保留相同 `.ime` 文件名和 KLID，升级只替换文件、不注销布局；必须在管理员虚拟机中复验。 |

## 4. 文件替换与删除原语

### 4.1 `ReplaceFileInUse(source, destination, preferred_backup)`

1. `destination` 不存在：把 `source` 复制到 `destination`。
2. `destination` 存在：先把 `destination` 改名为同目录唯一 `*.old-<guid>`（由事务预先写入状态）。
3. 复制 `source` 到原路径并刷盘。
4. 复制失败立即把备份改回原路径；恢复失败保留备份路径并上报失败。
5. 成功后的 `*.old-<guid>` 直到事务提交后才删除。

已经运行中的 TX / `.ime` 在改名后仍由原映射继续工作；旧进程不会被结束。

### 4.2 `RemoveOrDefer(path)` 与 `StageFileForRebootReplace`

- 文件能删则直接删；不能删时先改名成同目录唯一 `*.old-<guid>`，再把**唯一路径**交给 `MOVEFILE_DELAY_UNTIL_REBOOT`。
- 稳定路径本身永远不直接写入 `PendingFileRenameOperations`；只有目标本身是唯一版本目录内的文件或已经改名的唯一备份才这样做。
- 版本目录整体被使用时，不删除其中任何文件，而是按“全部文件 → 子目录 → 根目录”的顺序把整个版本目录及其对应 `dict\<id>` 安排到重启后删除。
- 重启替换先把 `source` 复制到目标同卷的 `*.new-<guid>`，再 `MoveFileExW(staged, target, MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)`；`.ime` 的暂存落在系统卷，自定义安装目录下的 `uninstaller.exe` 暂存在安装根卷。
- `PendingFileRenameOperations` 预检只看本次即将写入的精确稳定路径（`.ime`、`uninstaller.exe`）；旧版本目录的待删除项不阻止新安装。

## 5. 安装 / 覆盖安装事务

### 5.1 时序

```mermaid
sequenceDiagram
    participant U as 用户
    participant I as 安装器
    participant S as install-state
    participant V as 新版本目录
    participant D as 版本词库目录
    participant R as 注册/任务
    participant O as 旧版本

    U->>I: 启动安装/升级/修复
    I->>I: 预检：互斥、权限、路径/ACL、磁盘、payload、降级兼容
    I->>I: 恢复未完成事务（如有）
    I->>V: 部署新版本并记录全部文件指纹
    I->>D: 编译并校验版本词库
    I->>S: 写 Prepared / BackedUp（含旧版本路径与备份）
    I->>R: 尝试改名替换 .ime
    alt 可以完成改名替换
        I->>R: 停旧服务，更新 COM/TSF/IMM32 路径与服务任务
        I->>R: 启动新服务并等待 ready，校验文件/注册/IMM32
        I->>R: 更新 uninstaller.exe、快捷方式、用户上下文、卸载项
        I->>S: Committing → Cleaning → Normal
        I->>O: 提交后清理旧版本（被使用则安排重启删除）
    else 无法改名替换稳定路径
        I->>R: 保持旧注册不变；暂存替换并禁用旧服务开机任务
        I->>R: 注册开机 SYSTEM 收尾和登录用户收尾任务
        I->>S: PendingReboot
        I->>U: 安装尚未完成，重启后自动完成
    end
```

### 5.2 状态机

`Normal`、`Prepared`、`BackedUp`、`Switching`、`Verifying`、`Committing`、`Cleaning`、`PendingReboot`、`RepairRequired`、`Uninstalling`、`UninstallPendingReboot`。

状态文件为 `[install] format=2`，原子写入 `InstallRoot\maintenance\install-state`，并设置仅 Administrators/SYSTEM 可访问的 ACL。每次进入可能改变系统的步骤前保存状态；崩溃后 `RecoverInstallTransaction` 根据阶段回滚或完成清理。

### 5.3 步骤与回滚

| 步骤 | 实现 | 失败处理 |
|---|---|---|
| 1 预检 | 全局互斥、管理员、架构、`NormalizeLocalPath`/重解析点、磁盘空间、payload、降级确认与 settings 版本兼容 | 直接退出，无系统改动 |
| 2 部署 | 解压到管理员独占 `maintenance\staging-*`，复制到新版本目录并计算每个文件的 size/FNV-1a | 删除新版本目录与状态 |
| 3 编译 | 目标版本 `PinyinIME.exe --maintenance-compile-dict` 输出到 `dict\<version>-<buildId>`，校验 manifest | 删除新版本目录和词库目录 |
| 4 备份 | 记录旧目录/旧版本，备份 `settings.json`、`user.dict`，迁移旧扁平数据 | 清理新目录、备份和状态 |
| 5 切换 | `ReplaceFileInUse` 替换 `.ime`，停旧服务，更新 COM/TSF/IMM32 路径与服务任务 | 回滚替换、注册、任务并重启旧服务 |
| 6 自检 | 启动新服务等待 ready；校验文件指纹、TSF/COM 注册和 `.ime` | 回滚到旧版本 |
| 7 提交 | 替换 `uninstaller.exe`，公共快捷方式、卸载项、实际交互用户上下文 | 回滚到旧版本；用户上下文失败记警告不阻断 |
| 8 清理 | 清理 `*.old-*`、旧版本目录、旧词库、旧扁平布局和系统目录遗留项 | 只记警告，不改变安装成功结果 |

词库 manifest 的 stamp 由产品版本 `PINYINIME_VERSION` 与编译策略 revision 组成，不包含每次安装唯一的 `<buildId>`；安装器、编译维护命令和词库服务共用 `shared/dictionary_version_stamp.h` 中的同一个定义，因此新服务不会把安装器刚编译好的词库再次判定为过期。

词典服务的单实例互斥量使用 `shared/service_mutex_security.h` 中的显式 DACL，只允许 SYSTEM 和 Administrators 访问；普通令牌拿不到句柄，也就不能通过长期持有对象或抢先占用名称来阻断升级。SYSTEM 开机任务创建的互斥量对提权安装器可识别，其他令牌遇到 `ERROR_ACCESS_DENIED` 时按“服务仍存在”处理，而不是误判为未运行。停止服务时先发全局/本地停止事件等待优雅退出，再按唯一进程名 `PinyinIMEDictService.exe` 枚举所有版本目录和会话中的残留实例（同一产品只有一个全局单实例；必要时启用 `SeDebugPrivilege` 后终止），只有进程和互斥量都消失才返回成功；无法确认停止时安装停在切换注册前并回滚。服务就绪等待绑定本次启动的进程句柄，退出时报告具体退出码；未知 `--maintenance-*` 命令直接返回错误，绝不回退到设置界面。回滚优先使用新版本目录中的 `PinyinIME.exe`；若该文件缺失则安装器在当前进程内直接恢复旧注册和服务任务，绝不把新版维护命令交给旧版可执行文件。

迁移/升级/修复/重装/降级都不卸载 TSF profile、CLSID 和键盘布局，只更新注册路径。降级在修改系统前比较 `settings.json` 的 `configVersion` 与目标版本支持值，并要求用户确认。

回滚时，只有当 `user_data_modified_by_target=true` 时才用备份覆盖 `settings.json`/`user.dict`；本次切换和自检路径不写这两个文件，因此通常不会覆盖升级期间其他旧进程写入的学习记录。首次安装失败会撤销本次创建的注册、任务和版本目录，不删除已有用户数据。

## 6. 重启兜底

仅当 `.ime` 或 `uninstaller.exe` 改名替换失败时进入：

1. 重启前保持旧注册和旧服务可用，只完成步骤 1–4 并准备好新的版本目录/词库。
2. 把两个稳定文件复制到同卷 `*.new-<guid>`，记录目标指纹，并注册 `PendingFileRenameOperations`。
3. 禁用旧 `PinyinIME Dict Service` 开机任务，避免与服务抢跑；当前运行中的旧服务继续工作到关机。
4. 注册一次性 SYSTEM 计划任务：
   - `PinyinIME Install Finalize`：开机触发，运行 `PinyinIME.exe --maintenance-finalize --install-root <root>`。
   - `PinyinIME User Finalize`：用户登录触发，以 SYSTEM 包装器找到实际交互用户，再以该用户身份运行 `--maintenance-user-context`；不会使用 `WTSQueryUserToken`，也不写管理员账户的 HKCU。
5. 状态写 `PendingReboot`。界面只显示“安装尚未完成，重启后自动完成”，不强制重启，也不提供“立即重启/稍后重启”二选一提示。
6. 开机收尾校验重命名结果、部署文件指纹，执行步骤 5–8，成功后写 `Normal` 并删除自身任务；失败写 `RepairRequired` 并保留日志，下次运行安装器进入修复。若重启前再次运行安装器，`--maintenance-finalize` 返回等待状态（退出码 2）；重启后再次运行则可完成收尾。
7. 用户上下文任务在登录后以实际用户执行快捷方式、HKCU Run、首次安装的 IMM32 用户状态；失败则跳过并提示，不影响机器级安装状态。

## 7. 卸载流程

```mermaid
sequenceDiagram
    participant U as 用户/命令行
    participant X as uninstaller.exe
    participant R as 注册/任务
    participant F as 文件系统
    participant D as ProgramData

    U->>X: uninstaller.exe [/S] [/PURGE]
    X->>X: 取得安装/卸载全局互斥量；必要时复制到临时目录运行
    X->>R: 取消遗留 PendingReboot 任务，先注销 COM/TSF/IMM32
    X->>R: 停止本产品词库服务；删除服务任务
    X->>R: 删除快捷方式和当前用户 HKCU 项
    X->>F: 各版本目录/词库目录整体 RemoveOrDefer
    X->>F: 清理旧扁平布局和 System32/SysWOW64 产品遗留文件
    alt 保留用户数据（界面默认勾选，/S 默认）
        X->>D: 保留 settings.json、user.dict、logs，清理 dict 子目录
    else /PURGE 或界面取消勾选
        X->>D: SafeRemoveTree(%ProgramData%\PinyinIME)
    end
    X->>R: 删除卸载注册表项
    X->>F: 最后删除 maintenance\install-state
    X->>U: 成功；若有残留则提示重启后清除
```

- 卸载不依赖 `PinyinIME.exe` 存在，安装损坏时仍可注销注册、删除已知文件和清理卸载项。
- 卸载中断后再次运行会从 `install-state` 读取保存的 `preserve_user_data`，不再次询问。
- 卸载器先注销再停止服务，不再结束第三方进程、不再使用 Restart Manager 或 `explorer.exe` 令牌。
- 稳定路径先改名成唯一名称再安排重启删除；卸载后未重启即可重新安装，不会让延迟删除命中新文件。
- 静默模式：`/S` 默认保留用户数据，`/S /PURGE` 才删除。
- 返回码：`0` 完全成功；`3010` 成功但仍有重启后清理项；`1` 失败。

## 8. IPC 兼容与失败放行

- 保持 `IPC_PROTOCOL_ABI_VERSION = 3` 和原有共享内存/事件对象名；五处对象名不随版本后缀变化，确保尚未重启的旧 DLL 仍可与新服务通信。
- DLL 连接服务时保持非阻塞和 50 ms 单次查询限制；`DictClient::tryConnect()` 只在按键路径做轻量重连尝试。
- 服务不可用时，中文模式非 V 模式的字母和中文标点通过 `shared/ipc_fail_open.h` 判定为放行：已有原始组合先提交或取消，当前按键不吞掉，直接交还宿主应用；候选选择、退格、Esc 等已存在组合的操作仍可处理。V 模式不依赖词典服务，保持原有行为。
- 关闭/重启词典服务不会阻塞宿主 UI 线程，也不会让新按键丢失。

## 9. 测试

当前 Windows 11 x64 开发会话已实际执行并通过：`test_file_operations`、`test_runtime_paths`、`test_install_state`、`test_install_transaction`、`test_uninstall_flow`、`test_ipc_fail_open`、`test_dict_client_nonblocking`、`test_pinyin_settings`、`test_legacy_ime_registration`、x86 对应新增测试、统一 payload 打包（x86/x64/ARM64/ARM64X）以及 `test/run_installer_ui_tests.ps1`。以下虚拟机场景未在当前机器执行。

### 已实现并可在当前无提升会话运行的自动化测试

- `test_file_operations`：`ReplaceFileInUse` 唯一备份、失败恢复、`RemoveOrDefer` 非延迟路径、目录后序删除顺序、同卷延迟替换暂存。
- `test_runtime_paths`：版本目录 ID/安装根解析、版本词库路径和显式覆盖路径。
- `test_install_state`：格式 2 往返、期望文件与待改名指纹校验、非法根/UNC/父目录拒绝、旧格式 1 拒绝。
- `test_install_transaction`：通过编译期 `PINYINIME_INSTALLER_TESTING` 钩子注入步骤 5–7 失败并验证旧 `.ime`/`uninstaller.exe` 恢复、新目录删除、提交成功和 Prepared 事务恢复；测试钩子不进入发布安装器。
- `test_uninstall_flow`：卸载根解析、中断卸载保留选项恢复、旧扁平文件清理、文件树删除。
- `test_service_manager`：模拟 DACL 拒绝访问的 SYSTEM 式单实例互斥量，验证仍能识别旧服务、等待其退出后再启动新服务；覆盖停止事件不可打开时按进程名强制停止，以及启动前退出时的具体退出码。
- `test_ipc_fail_open`：服务不可用放行规则、V 模式/修饰键/Caps Lock 不误放行、中文标点放行。
- 既有 `test_dict_client_nonblocking`、`test_pinyin_settings`、`test_legacy_ime_registration` 等回归测试。

### `test/run_installer_ui_tests.ps1`

检查现有安装/卸载对话框、默认保留数据复选框、重启兜底完成页（不强制重启）、源码中已删除 Restart Manager/旧 deferred 路径、新事务/状态/文件原语存在，以及 setup payload 中 x86/x64/ARM64 文件、OpenCC、rime-ice 资源和当前 x64 `uninstaller.exe`。

### 需要管理员虚拟机的实机验收

1. 首次安装；卸载；不重启再次安装。
2. 从当前发布旧版本覆盖安装；同版本修复；降级。
3. 步骤 2–7 分别注入失败，旧版本保持可打字。
4. 步骤 5 中途终止安装器，再运行恢复。
5. 真实占用下模拟改名失败，走重启兜底并验证重启后无残留。
6. 标准用户输入管理员密码提权，确认用户级配置写入实际交互用户。

未在当前机器执行的场景不会在交付说明中写成通过。

## 10. 已知限制

- `settings.json`/`user.dict` 本次不改变格式；若未来引入旧版本无法读取的字段，必须迁移到新文件名并保留旧文件。旧进程仍可能抹掉它不理解的新设置项，这是新旧共存期间无法完全消除的兼容限制。
- `ImmInstallIME` 在 `.ime` 改名替换后的有效性仍必须在提升权限虚拟机中验证。
- 真实多用户/快速用户切换、ARM64/ARM64X 实机加载、重启后计划任务执行和提权账户提权场景依赖对应 Windows 虚拟机；当前自动化只验证纯逻辑、文件操作和回调状态机。
- 用户级 HKCU/快捷方式/首次安装输入法激活在无法确定交互用户时会跳过并提示，不写管理员账户的 HKCU。
