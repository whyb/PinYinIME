# PinyinIME 安装、覆盖安装与卸载流程设计（初稿）

> 本文档先于实现落地，最终实现完成后会把“待实现/已实现”标注替换为与代码一致的说明。

## 1. 目标与边界

安装、覆盖安装、修复、重装、降级和卸载统一采用：

**部署到新版本目录 → 切换注册 → 清理旧版本**。

正常路径不结束第三方进程，不重启 Explorer，不强制重启系统。只有无法改名替换稳定路径文件时才进入重启兜底。

不会改动 `settings.json` 和 `user.dict` 的已发布格式；新旧版本可以同时读取这些共享用户数据。安装器不会在切换前删除旧目录中的任何文件，因为旧进程仍可能按需读取同目录资源。

## 2. 预期目录布局

```text
<InstallRoot>\                             默认 %ProgramFiles%\PinyinIME
  uninstaller.exe                          固定路径
  maintenance\install-state                管理员/SYSTEM 可写的事务状态文件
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

### 安全不变量

- `%ProgramData%\PinyinIME` 继续允许普通用户和 AppContainer 访问，用于设置、用户词库和日志；这里不得存放会被提权进程或 SYSTEM 执行的文件，也不得作为安装事务的信任来源。
- `install-state` 只放在 `<InstallRoot>\maintenance\`，ACL 仅允许 Administrators 与 LocalSystem 写。
- 自定义安装目录必须：不是卷根、不是 UNC/设备路径、路径上不存在重解析点、可设置“管理员/SYSTEM 可写、AppContainer 可读”的 ACL。
- 旧位置 `%ProgramData%\PinyinIME\install-state.ini` 只视为不可信遗留物：识别后清理，不根据其内容执行任何文件、注册表或服务动作。
- 卸载注册表项保持 `InstallLocation` 指向 `InstallRoot`，并新增 `CurrentVersionDir` 指向当前版本目录；快捷方式、图标、服务任务、`imm32_ime.cpp` 均使用后者。

## 3. 最小实验结论（Windows 11 当前环境）

| 假设 | 结果 | 证据 |
|---|---|---|
| 已被加载的 DLL / `.ime` 可以在同一卷内改名，原路径随后放入新文件 | 已验证通过 | 将 `PinyinIMETSF.dll` 复制到临时目录并 `LoadLibraryW` 加载，随后同名改名为 `.old.dll`、在原路径复制新文件，两步均成功。 |
| 修改 `InprocServer32` 后，新进程加载新 DLL，旧进程继续运行 | 已验证通过 | 临时注册 HKCU 测试 CLSID；进程 A 加载版本 1 后，将服务器 DLL 改名并把版本 2 放到原路径；进程 B 新建对象得到版本 2，进程 A 再次创建对象仍成功得到版本 1。 |
| `ImmInstallIME` 注册在 `.ime` 改名替换后仍有效 | 未能在当前非提升会话执行 | `ImmInstallIME` 需要写入系统目录与 HKLM。实现保留相同 `.ime` 文件名与 KLID，升级只替换文件、不注销布局；该假设仍需在管理员 VM 中复验。 |

没有发现上述假设不成立的证据。第三项必须在发布前由带管理员权限的虚拟机测试补上；若届时失败，应停止采用“保留 KLID、替换 `.ime` 文件”的方案。

## 4. 文件替换与删除原语

公共头文件：`shared/file_operations.h`。

### 4.1 `ReplaceFileInUse(src, dst)`

1. `dst` 不存在：直接把 `src` 复制到 `dst`。
2. `dst` 存在：先把 `dst` 改名为同目录的 `*.old-<guid>`。
3. 把 `src` 复制到原 `dst`。
4. 复制失败时立即把备份改回原路径；恢复失败必须保留备份路径并上报事务失败。
5. 成功后的 `*.old-<guid>` 交给事务状态跟踪，提交完成前不得删除；回滚时用它恢复原文件。

绝不允许直接 `CopyFile(..., FALSE)` 覆盖可能正在被加载的稳定路径文件。

### 4.2 `RemoveOrDefer(path)`

- 文件能删则直接删；不能删时先改名为同目录唯一 `*.old-<guid>`，再通过 `MoveFileExW(unique, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT)` 安排重启删除。
- 永远不对未来可能复用的稳定路径安排延迟删除。
- 版本目录路径本身唯一：如果目录仍被使用，不删除其中任何文件，而是按“文件 → 子目录 → 根目录”的顺序安排整个目录重启删除；同时安排对应的 `dict\<version>-<buildId>` 目录。

`PendingFileRenameOperations` 预检只关心**本次安装即将写入的精确稳定路径**。旧版本目录或其待删除项不作为中止条件。

## 5. 安装 / 覆盖安装事务

### 5.1 时序

```mermaid
sequenceDiagram
    participant U as 用户
    participant I as 安装器
    participant S as 事务状态
    participant V as 新版本目录
    participant D as 词库目录
    participant R as Windows 注册/任务
    participant O as 旧版本

    U->>I: 启动安装/升级/修复
    I->>S: 恢复未完成事务（如有）
    I->>I: 预检：互斥、权限、路径、ACL、空间、payload、兼容性
    I->>I: 解压 payload 到管理员独占暂存目录
    I->>V: 部署新版本文件并校验
    I->>S: 写 Prepared（含目标目录、旧版本信息）
    I->>D: 编译词库到新版本词库目录
    I->>I: 备份 settings.json / user.dict（只读复制）
    I->>S: 写 BackedUp
    I->>R: 记录旧注册/任务，继续使用旧注册
    I->>R: 尝试替换 .ime 等稳定文件
    alt 可立即替换
        I->>R: 停旧服务，更新 COM/TSF/IMM32 路径与服务任务
        I->>R: 启动新服务并等待 ready，自检
        I->>S: 写 Verifying
        I->>R: 更新卸载项、快捷方式、uninstaller.exe
        I->>S: 写 Normal
        I->>O: 提交后清理旧版本（被占用则安排重启清理）
    else 稳定文件无法改名
        I->>I: 回滚已做的临时替换
        I->>R: 同卷暂存文件并注册 PendingFileRenameOperations
        I->>R: 禁用旧服务开机任务，注册开机 SYSTEM 收尾任务
        I->>S: 写 PendingReboot
        I->>U: 显示“安装尚未完成，重启后自动完成”
    end
```

### 5.2 事务阶段

- `Normal`：已提交，无进行中的事务。
- `Prepared`：新版本已部署、词库已编译、旧版本与用户数据已记录/备份。
- `BackedUp`：可以开始切换。
- `Switching`：正在替换稳定文件或更新注册。
- `Verifying`：注册已切换，正在自检。
- `Committing`：正在写卸载项、快捷方式和固定路径卸载器。
- `Cleaning`：已提交，正在清理旧版本；失败只记日志，不回滚。
- `PendingReboot`：改名兜底已排程，等待重启或再次运行安装器完成。
- `RepairRequired`：无法安全继续，等待安装器修复；不得自动删除用户数据。
- `Uninstalling`：卸载进行中。
- `UninstallPendingReboot`：卸载逻辑已完成但仍有重启删除项。

每次进入一个可能修改系统状态的步骤前，原子写状态文件；每步都是幂等的。

### 5.3 步骤与回滚

| 步骤 | 内容 | 失败处理 |
|---|---|---|
| 1 预检 | 全局互斥、管理员、架构、磁盘空间、路径/ACL、payload、兼容性 | 直接退出，无系统改动 |
| 2 部署 | 解压并复制到新的版本目录，校验必需文件 | 删除本次新建目录 |
| 3 编译 | `dict_compiler.exe` 输出到新的 `dict\<version>-<buildId>` | 删除新目录及新词库目录 |
| 4 备份 | 记录旧版本目录、旧注册信息；复制备份 `settings.json`、`user.dict` | 删除新目录、新词库目录 |
| 5 切换 | 替换 `.ime` 等稳定文件；停旧服务；更新 COM/TSF 路径与服务任务；首次安装时建立必要 profile/KLID | 回滚文件、注册、任务并重启旧服务 |
| 6 自检 | 启动新服务并等待 ready；校验注册路径、`.ime` 与运行目录 | 回滚到旧版本 |
| 7 提交 | 写卸载项、快捷方式、固定路径 `uninstaller.exe`，状态置 `Normal` | 回滚到旧版本 |
| 8 清理 | 旧版本目录、旧词库目录、`*.old-*`、遗留系统目录文件 | 只记日志，不算安装失败 |

覆盖安装、修复、重装、降级都不走卸载流程。升级只更新注册指向的路径，不注销 CLSID、TSF profile 或键盘布局。

### 5.4 回滚规则

- 首次安装失败：撤销本次创建的 COM/TSF/KLID/任务/快捷方式，删除新版本目录、词库目录和固定路径文件。
- 已有安装失败：恢复旧 `.ime`、旧 `uninstaller.exe`、旧 COM/TSF 路径、旧服务任务、旧卸载项与快捷方式，并重新启动旧服务。
- 用户数据只有在**目标版本明确改写过它**时才用备份覆盖；仅部署和自检不会改用户数据。这样旧进程在升级期间产生的学习记录不会被回滚覆盖。
- 回滚本身也写状态；如果回滚失败，状态置 `RepairRequired` 并保留所有备份。

## 6. 改名失败时的重启兜底

仅当稳定路径文件改名失败时进入，不是用户选项。

1. 重启前完成步骤 1–4，并撤回刚才已做的切换。
2. 把待替换文件复制到目标同卷的 `*.new-<guid>` 暂存路径，`MoveFileExW(staged, target, MOVEFILE_DELAY_UNTIL_REBOOT | MOVEFILE_REPLACE_EXISTING)`。
3. 旧的版本目录和词库目录直接按唯一路径的规则安排重启删除。
4. 禁用旧版本的服务开机任务，避免与服务收尾任务竞争；旧服务进程可以继续运行到关机。
5. 注册一次性、开机触发、SYSTEM 身份的 `PinyinIME Install Finalize` 任务，执行新版本 `PinyinIME.exe --maintenance-finalize --install-root <root>`。
6. 把状态置为 `PendingReboot`。安装器完成页显示“安装尚未完成，重启后自动完成”，不强制重启。
7. 开机收尾任务验证待重命名目标与部署文件，执行步骤 5–8；成功删除自身任务并写 `Normal`；失败写 `RepairRequired`、记录日志并保留状态。
8. 需要 HKCU 或切换输入法的操作由登录阶段的 SYSTEM 包装任务以实际交互用户身份执行；无法确定交互用户时跳过并提示，不写提权账户的 HKCU。
9. 启动时如果发现 `PendingReboot` 已实际完成，安装器也执行同一收尾流程，作为任务未运行时的恢复路径。

## 7. 卸载流程

```mermaid
sequenceDiagram
    participant U as 用户/命令行
    participant X as 卸载器
    participant R as 注册表/任务
    participant F as 文件系统
    participant D as ProgramData

    U->>X: uninstaller.exe（可带 /S /PURGE）
    X->>X: 取得互斥量；必要时复制自身到临时目录运行
    X->>R: 先注销 COM / TSF / IMM32
    X->>R: 停词库服务、删除服务任务
    X->>R: 删除快捷方式与自启动项
    X->>F: 对全部版本目录、.ime、InstallRoot 执行 RemoveOrDefer
    alt 保留用户数据（默认与 /S）
        X->>D: 保留 settings.json、user.dict
    else /PURGE 或界面取消勾选“保留用户设置和词库”
        X->>D: RemoveOrDefer ProgramData\PinyinIME
    end
    X->>R: 删除卸载注册表项
    X->>F: 最后删除 maintenance\install-state
    X->>U: 完成或提示“已卸载，残留文件将在下次重启时清除”
```

- 卸载不要求 `PinyinIME.exe` 存在，安装损坏时仍可执行。
- 卸载中断后再次运行按状态继续，不再次询问是否保留数据。
- 卸载后未重启即可重新安装：所有稳定路径都先改名到唯一名称，再安排延迟删除，新安装写入的是新路径/新名称。
- 静默模式：`/S` 默认保留用户数据；`/S /PURGE` 才删除。
- 返回码：`0` 完全成功；`3010` 成功但仍有重启删除项；`1` 失败。

## 8. IPC 兼容与失败放行

- 保持 `IPC_PROTOCOL_ABI_VERSION = 3` 和现有共享内存/事件对象名，仅当 ABI 变化时才在对象名加入版本后缀。
- 新服务继续使用既有对象名，尚未重启的旧 DLL 可以正常通信。
- DLL 在字典服务未就绪/连接失败时不得吞掉用户按键或阻塞界面线程：在中文模式、非 V 模式下启动新一次文稿输入时，按键直接交给宿主应用；已存在的组合串先安全结束/提交，再放行后续按键。`init()` 和重连路径保持无阻塞，IPC 查询保持 50 ms 上限。

## 9. 测试与验收

### 自动化单元/集成测试

- `test_file_operations`：`ReplaceFileInUse` 改名备份、复制失败恢复、`RemoveOrDefer` 延迟删除、版本目录“文件→目录”排程顺序。
- `test_install_state`：格式 v2 读写、严格路径校验、旧 ProgramData 状态只读识别、原子保存/删除、注入失败点后的状态恢复。
- `test_installer_transaction`：安装步骤 2–7 注入失败后的回滚；切换中断后再次运行；提交后清理失败不改变成功结果；首次安装失败清场。
- `test_uninstall_flow`：损坏安装仍可卸载、`/S` 保留数据、`/S /PURGE` 删除数据、卸载后未重启重装、返回码 0/3010/1。
- `test_dict_fail_open`：服务不可用时 `DictClient`/按键策略不阻塞、不吞键；服务恢复后自动重连。
- `run_installer_ui_tests.ps1`：更新为新流程文案/控件，不再以源码关键字证明旧 Restart Manager、deferred 安装流程存在。

### 虚拟机手工验收

保留记事本、Explorer 和一个 32 位老程序打开：

1. 首次安装；卸载；不重启再次安装。
2. 从当前发布旧版本覆盖安装；同版本修复；降级。
3. 步骤 2–7 分别注入失败，确认旧版本仍能正常打字。
4. 步骤 5 中途终止安装器，再次运行能恢复。
5. 模拟稳定文件改名失败，走重启兜底并验证重启后清理完整。
6. 标准用户输入管理员密码提权，确认用户级快捷方式/HKCU 写入实际交互用户。

未在真实 VM 中执行的项目在交付说明中明确标为未执行。

## 10. 已知限制与后续

- 当前版本不改变 `settings.json`/`user.dict` 格式；若未来引入旧版本无法读取的字段，必须迁移到新文件名并保留旧文件。旧进程仍可能覆盖它不理解的新设置项，这一点在格式升级时另行处理。
- 首次安装的 KLID 用户默认提升必须在实际交互用户上下文中完成；无法确定交互用户时跳过并提示。
- ARM64/ARM64X、WOW64、快速用户切换和真实重启后的文件操作结果依赖对应 Windows 硬件/VM，自动化测试只验证代码路径和静态布局。
- Restart Manager、Explorer 强杀/重启、`--deferred-replace` 后台接力安装以及服务侧 PendingReboot 收尾代码将在对应重构完成后删除。
