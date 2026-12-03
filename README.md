# 极简拼音输入法 (PinyinIME)

## 为什么会有这个项目

受够了某狗输入法。

弹窗广告铺天盖地，关都关不掉——关闭按钮小得跟蚂蚁似的，点歪了直接弹出一整个浏览器窗口。这还不算完，用着用着发现电脑上莫名其妙多了一堆根本没装过的软件：某狗桌面壁纸、某狗浏览器、某某垃圾清理工具……我**保证**不是我装的，我**绝对**没有点过任何"安装"按钮。某狗在后台一声不吭就给你塞进来，跟小偷没什么两样。

这种流氓行径必须谴责。一个输入法而已，凭什么监听你的键盘、统计你的词频、扫描你的硬盘、把你的输入习惯上传到它们服务器？凭什么弹广告、装全家桶？

于是就有了这个项目——**一个极简的拼音输入法，开源，不需要联网，隐私完全可控**。没有广告，没有后台，没有全家桶，更没有藏在角落里的"推荐安装"。代码干净透明，每一行都看得见。

功能上也没含糊：支持全拼/双拼/简拼、模糊音（z/zh、c/ch、s/sh、n/l、f/h、en/eng、in/ing）、繁简体一键切换（2000+ 字符映射 + 词汇级消歧 + 两岸 IT 术语差异）、用户自定义词库、词频自动学习、DP 拼音分割（输入 `haiyoumeiyou` 自动拆成「还有没有」）、多皮肤配色、候选词数量可调……该有的都有。

一句话：**我的输入法，我做主。**

## 使用实录

![webp](https://raw.githubusercontent.com/whyb/PinYinIME/main/imgs/video.webp)

## 特性

### 🚫 反流氓
- **零联网**: 不联网、不上传、不收集隐私
- **零广告**: 没有弹窗，没有推广，永远不会有
- **零捆绑**: 不安装任何第三方软件
- **代码可审计**: 开源，每个人都能看

### 🎯 核心输入
- **全拼 / 双拼 / 简拼**: 全拼模式支持完整拼音和首字母缩写（`nh` → 你好）；双拼模式支持 7 种双拼键位方案
- **7 种双拼**: 自然码、小鹤、微软、搜狗、智能 ABC、拼音加加、紫光；全部复用同一份 rime-ice 全拼词库，在查询前转换为全拼
- **DP 拼音分割**: 输入长串拼音自动拆成词组（`haiyoumeiyou` → 还有没有）
- **连续词汇组句**: 基于词/短语格做通用 beam 搜索，支持多个词条连续拼接（如 `beijingnihao` → 北京你好、`chuangqianmingyueguangysdss` → 床前明月光疑是地上霜）
- **内置词库**: 基于 [rime-ice](https://github.com/iDvel/rime-ice) 词典，约 64.8 万拼音 key、142 万词条，含 46,000+ 单字和大量词组
- **增量查询**: 长词通过引擎自动分割为短音节逐轮查询，无需在词库中存储长词条（`nihao` → 你好 作为一轮，`shijie` → 世界 作为下一轮）
- **用户词库**: 按拼音与词语去重学习，近期选择会提高排序权重
- **延迟保存**: 输入过程中只更新内存，退出或切换输入法时再合并保存
- **Shift 切换中英文**: 中文输入过程中按 Shift 直接切换纯英文模式（当前拼音以英文字母形式上屏），再按 Shift 切回中文

### 🎨 外观
- **预设皮肤**: 9 款配色（5 款暗色：墨黑、炭灰、暖咖、墨绿、藏蓝；4 款亮色：浅灰、纯白、暖米、墨绿）
- **自定义配色**: 通过取色器自由选择主色调，自动生成整套配色
- **候选词数量**: 3-9 个可调
- **字体大小**: 12-36px 可调
- **横排 / 竖排**: 候选框自由切换
- **圆角 / 直角**: 候选框圆角可开关，即时生效
- **候选翻页**: 支持 `-/=`、`,/.`、`[/]`、`Tab` 以及 `PageUp/PageDown` 多组翻页热键

### 🔧 高级功能
- **模糊音**: 支持 7 组模糊音（z/zh、c/ch、s/sh、n/l、f/h、en/eng、in/ing）
- **繁简体转换**: ~2000 字符映射 + ~150 词汇级消歧 + ~40 两岸 IT 术语
  - 一简对多繁智能消歧（如「发」→「發/髮」、「后」→「後/后」）
  - 最长词匹配优先策略
- **中文标点**: 自动转换 `，。！？——「」`（可在设置中开关）
- **设置窗口**: 纯 Win32 自绘 UI，四分类设置 + 关于页，圆角窗口 + 自绘标题栏
- **用户词典管理**: 可视化增删改查
- **系统注册**: 可注册为 Windows 系统输入法，集成到语言栏，支持开机自启
- **统一应用图标**: 同一套多尺寸 ICO 用于 EXE、设置窗口和系统托盘

### 🖥️ 技术亮点
- **TSF 文本服务框架**: 基于 Windows Text Services Framework (TSF) 实现，告别全局键盘钩子
- **排序数组词库**: dict.bin 采用排序数组 + 二分查找（O(log n)），编译秒级完成，文件约 31MB
- **内存映射加载**: dict.bin 通过 MapViewOfFile 零解析加载，OS 按需调页，物理内存仅占用访问过的页面
- **沙盒穿透**: 命名对象使用 WD + AC 双重 DACL，兼容 Chrome/Edge/UWP 等沙盒应用
- **UIAutomation + TSF GetTextExt 双模光标检测**: 精准定位文本输入光标，候选框绝不挡字
- **自绘候选窗口**: GDI+ 纯手工绘制，圆角 + 渐变边框 + 选中反色，无 Qt/Electron 依赖
- **DisplayAttributeProvider**: TSF 标准组合文本下划线样式，内联拼音显示带虚线标识
- **CompartmentEventSink**: 监听系统 IME 开关状态，系统关闭输入法时自动提交残留文本

---

## 编译

### 环境要求
- Windows 10+
- Visual Studio 2022 (带 C++ 桌面开发工作负载)
- CMake 3.16+

### 构建

仓库根目录的 `VERSION` 是唯一版本源，当前内容为：`v0.0.8`。CMake、EXE 文件版本、安装器文件名和 CI 发布名都会读取该文件；Git tag 必须与它一致。

```cmd
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

输出：
- `build/Release/PinyinIMETSF.dll` — TSF 文本服务 DLL
- `build/Release/PinyinIMEDictService.exe` — 后台词库服务
- `build/Release/PinyinIME.exe` — 设置/维护程序
- `build/Release/dict_compiler.exe` — 离线词库编译器
- `build/Release/uninstaller.exe` — 正式卸载程序
- `build/Release/installer.exe` — 单文件安装器（内部已附加 DLL/EXE/cn_dicts/卸载器等全部 payload）

`dict.bin` / `dict_hotwords.bin` 不再由普通构建生成，而是由安装器在首次安装或升级时编译到运行时数据目录。

生成带完整 payload 的安装包：

```cmd
cmake --build build --config Release --target package_installer
```

输出：`build/Release/installer.exe`，并同步复制为 `build/package/PinyinIME-Setup-v0.0.8.exe`。两者是同一个自包含单文件安装器，内部包含程序文件、`dict_compiler.exe`、`cn_dicts/`、`uninstaller.exe` 等全部 payload，不依赖相邻文件或 Inno/NSIS/Electron/Qt 运行时。

技术选型：安装器采用自研原生 Win32 bootstrapper，而不是 Inno Setup、WiX 或 NSIS。原因是项目需要精确产出 `installer.exe` / `uninstaller.exe`、复用现有 C++ 注册代码、保持单 EXE 自包含、自定义现代页面，并直接控制 Restart Manager 与 `MoveFileExW(MOVEFILE_DELAY_UNTIL_REBOOT)`；同时该方案只依赖 Windows SDK/CMake，天然适合 GitHub Actions。


所有产物均静态链接 CRT (`/MT`)，无需安装任何运行时。

### 数据目录

正式安装模式仅支持 All Users：

- 程序：`%ProgramFiles%\PinyinIME`
- 运行时数据：`%ProgramData%\PinyinIME`

运行时数据目录由安装器创建并设置 ACL（Authenticated Users: Modify；Administrators: Full Control），包含：

- `settings.json`
- `user.dict`
- `dict.bin`
- `dict_hotwords.bin`
- `logs/`
- `cache/`

覆盖升级不会清空 `settings.json` 或 `user.dict`。旧版安装目录中的 `pinyin_config.ini` 会迁移为 `settings.json`。

### 测试

项目附带一个轻量级词库查询测试工具，可直接验证拼音候选词，无需注册 IME 或启动 IPC 服务：

```cmd
# 构建
cmake --build build --config Release --target test_partial

# 查询任意拼音的候选词
build\Release\test\Release\test_partial.exe nihao
build\Release\test\Release\test_partial.exe zhongg
build\Release\test\Release\test_partial.exe xianz
```

工具直接读取 `dict.bin` 进行精确匹配 + 前缀搜索，输出 Top 20 候选词及频率。支持未输完的拼音，例如：

```
> test_partial.exe xianz
══ "xianz" ══
  Exact: none
  Prefix: 294 results: 现在(503182) 限制(500607) 现状(500251) 闲置(89840)...
```

双拼映射、配置兼容和端到端词库查询测试：

```cmd
cmake --build build --config Release --target test_double_pinyin --target test_double_pinyin_dict --target test_pinyin_settings --target test_compose
build\Release\test\Release\test_double_pinyin.exe
build\Release\test\Release\test_double_pinyin_dict.exe
build\Release\test\Release\test_pinyin_settings.exe
```

`test_double_pinyin` 验证 7 套映射和全部有效音节；`test_double_pinyin_dict` 验证双拼输入经转换后能命中真实 `dict.bin`；`test_pinyin_settings` 验证旧配置兼容、输入模式/方案持久化和原子保存；`test_compose` 验证长词缩写、整句命中和多词条连续拼接。
还有完整的 IPC 集成测试（需要两个终端）：

```cmd
cmake --build build --config Release --target test_service --target test_client
:: 终端 1: build\Release\test\Release\test_service.exe
:: 终端 2: build\Release\test\Release\test_client.exe -v
```

测试客户端模拟逐字母打字，逐击键显示候选词，最后以退出码报告通过/失败。

---

## 使用方法

### 正式安装
1. 运行 `PinyinIME-Setup-vX.Y.Z.exe`，安装器会自动请求 UAC 管理员权限
2. 检查或自定义安装目录；已有安装会自动进入覆盖升级流程
3. 安装器会显示真实复制进度，并自动编译词库、注册 COM/TSF、创建全用户启动任务、启动后台服务
4. 完成后可勾选“启动设置程序”
5. 使用 **Win+Space** 切换到 PinyinIME

卸载入口位于 **Windows 设置 → 应用 → 已安装的应用 → PinyinIME**，或运行安装目录中的 `uninstaller.exe`。卸载确认页默认不勾选“保留用户设置和词库”；勾选后只删除程序文件，未勾选则同时删除 `%ProgramData%\PinyinIME`。

升级和文件占用处理：
- 优先使用 Restart Manager 温和关闭占用文件的程序，并在安装后重启这些程序
- 用户可选择重试或忽略
- 无法立即替换/删除的文件使用 `MoveFileExW(..., MOVEFILE_DELAY_UNTIL_REBOOT)`，重启 Windows 后自动完成

### 从源码手动注册（开发）
1. 运行 `build\Release\PinyinIME.exe`（需**管理员权限**）
2. 打开设置 → 点击「📌 注册输入法到系统」
3. 进入 **Windows 设置 → 时间和语言 → 语言 → 中文 → 键盘 → 添加键盘 → PinyinIME**
4. 使用 **Win+Space** 切换到 PinyinIME

手动注册同样复用安装器使用的 COM/TSF 与后台服务逻辑，并将词库编译到 `%ProgramData%\PinyinIME`。

## 简繁转换

基于《简化字总表》三表体系：

- **表一** (~350 字)：不作简化偏旁的简化字
- **表二** (~132 字 + 14 简化偏旁)：可作简化偏旁的简化字
- **表三** (类推简化，1500+ 字)：应用表二偏旁类推简化

转换策略：**最长词匹配优先** → 单字映射回退，确保「一简对多繁」正确消歧。

词汇覆盖：
- 一简对多繁词组消歧 ~150 对（如 出发→出發 / 头发→頭髮）
- 两岸 IT 词汇差异 ~40 对（如 软件→軟體、鼠标→滑鼠、服务器→伺服器）

---

## 自学习机制

每次选择候选时：

1. 按“拼音 + 候选词”去重更新内存中的学习权重，不会重复追加记录
2. 当前选择的权重提高，同一拼音下的其他候选按比例衰减
3. 下次输入相同拼音时，学习过的候选优先显示
4. 输入过程中不写磁盘；关闭或切换输入法时再合并、去重并原子保存到 `user.dict`
5. 多个应用进程保存时会先合并磁盘上的最新记录，避免互相覆盖


---

## 许可证

本项目采用 **GNU General Public License v3.0 (GPL-3.0)** 授权，完整条款见 [LICENSE](LICENSE)。

你可以自由使用、研究、修改和再分发本项目。分发修改后的版本时，需要继续以 GPL-3.0 授权，并按许可证要求提供对应的源代码。
