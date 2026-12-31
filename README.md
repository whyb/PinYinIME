# 极简拼音输入法（PinyinIME）
<p align="center">
    <img src="assets/PinyinIME.svg" width="256" />
</p>
<p align="center">
   <a href="https://www.microsoft.com/windows">
        <img src="https://img.shields.io/badge/Windows-10%2F11-0078D6?style=flat-square&logo=windows&logoColor=white" />
   </a>
   <a href="https://github.com/whyb/PinYinIME/actions/workflows/build.yml">
      <img src="https://github.com/whyb/PinYinIME/actions/workflows/build.yml/badge.svg" />
   </a>
   <a href="https://github.com/whyb/PinYinIME/blob/main/LICENSE">
      <img src="https://img.shields.io/github/license/whyb/PinyinIME?style=flat-square" />
   </a>
   <a href="https://github.com/whyb/PinyinIME/releases/latest">
      <img src="https://img.shields.io/github/v/release/whyb/PinyinIME?style=flat-square" />
   </a>
   <a href="https://deepwiki.com/whyb/PinYinIME"><img src="https://deepwiki.com/badge.svg" alt="Ask DeepWiki"></a>
</p>

一个面向 Windows 10/11 x86、x64 和 ARM64 的离线 TSF 极简拼音输入法，使用 C++17 和原生 Win32 / GDI+ 实现，不依赖任何UI框架（Qt、MFC等）。不联网、不弹广告、不捆绑别的软件，输入内容只在本机处理。

## 使用演示

输入与候选窗：

![输入演示](imgs/video.webp)

设置窗口：

![设置窗口](imgs/settings.webp)

## 为什么会有这个项目

最开始做这个项目，原因很简单：我想找一个安静、可信、能长期用的拼音输入法。

受够了弹窗广告、关不掉的推广，以及“只是装了个输入法，怎么又多了浏览器和清理工具”的经历。输入法权限高，每天都要用，输入内容也不该变成生意。

所以这里的取舍很直接：不联网、不上传、不统计，不塞广告，不做捆绑安装；核心逻辑和词库都放在本机，代码开源。功能可以少一点，但不能在背后搞小动作。

## 功能说明

### 输入方式与组句

- **全拼和双拼**：全拼模式支持完整拼音；双拼支持自然码、小鹤、微软、搜狗、智能 ABC、拼音加加、紫光七套方案。
- **首字母缩写（简拼）**：全拼模式下可以直接输入词库里已经编译好的首字母键，例如 `nh` 出“你好”。
- **模糊音**：支持 `z ↔ zh`、`c ↔ ch`、`s ↔ sh`、`n ↔ l`、`f ↔ h`、`r ↔ l`、`an ↔ ang`、`en ↔ eng`、`in ↔ ing`、`huang ↔ wang` 十组双向模糊音。
- **自动拼音纠错**：全拼输入时可在词库与输入”中开启“自动拼音纠错”（默认开启）。纠错规则来自 `WhybPinyinDict/pinyin_typo.tsv`，按表中的“正确拼音 → 常见错误拼写”进行映射，例如 `chng` 会同时尝试 `chang`、`cheng`、`chong`；多音节输入会结合本地词库、词频和已有上下文选择候选，如果多个纠正结果都能匹配词库，则都会进入候选列表。
- **音节切分和组合串编辑**：全拼输入时，显示串会按合法音节自动加分隔符，例如 `nijintian` 显示成 `ni'jin'tian`；真实缓冲里不保存这些自动分隔符。输入过程中按 `'` 可以手动切换音节边界，左右键可以在组合串内部移动光标，Backspace 和 Delete 分别删除光标前后的字符。
- **长串切分和组句**：基于词库和词格做动态规划、beam 搜索和多词拼接，不需要把整句话提前存成一个词条。`haiyoumeiyou` 可以拆成“还有没有”，`beijingnihao` 可以拼成“北京你好”。
- **局部提交和上下文续选**：如果选中的候选只消费了前面几个音节，就先上屏这一段，剩下的输入继续留在组合串里；已经确认的文字会作为上下文，影响后面一轮候选的排序。
- **候选排序**：精确全拼词排在前面；完整候选词优先于只覆盖一部分输入的片段；前缀补全按可见字数从短到长，再结合词频、用户权重和上下文排序。排序只使用本地词典、词图和用户学习记录，没有在线模型。

### V 模式

V 模式是一个查表式符号输入模式，用来打特殊符号，不是普通拼音词库的一部分，也不是 U 模式。它只读取安装目录里的 `cn_dicts\symbols_v.yaml`（全拼）或 `cn_dicts\symbols_caps_v.yaml`（双拼），表里的顺序就是候选顺序。

- **开关**：设置 → 常规输入 → 开启 V 模式，默认开启。
- **进入方式**：全拼模式下输入首字母 `v` 进入；双拼模式下必须先在空组合串时按 `Shift+V` 进入。双拼里的普通小写 `v` 仍然是正常编码。
- **帮助表**：只按 `v`（双拼是 `V`）就会直接显示帮助索引；`vhelp` / `vlist`（双拼是 `Vhelp` / `Vlist`）也可以手动打开。帮助表里列出了每组符号的查询键。
- **可以查什么**：字母变体、数字变体、常用符号、电脑键盘符号、标点、象棋、麻将、骰子、扑克、表情、天气、音乐、两性符号、八卦、星座、几何、箭头、数学符号、带圈数字、分数、罗马数字、上下标、希腊字母、俄语字母、月份、日期、时间、天干地支、节气、单位、货币、汉字结构、偏旁、部首、笔画、拼音、注音、假名、韩文等。比如 `va` 是带声调字母，`vszq` 是带圈数字，`vxq` 是象棋棋子，`vbh` 是笔画符号。
- **按键规则**：V 模式里的字母区分大小写，按住 Shift 输入字母会保留大写。`0` 始终作为查询字符追加；`1–9` 在已有候选时用来选词，没有候选或刚输入触发键时作为查询字符追加，所以 `v0`、`v10` 这类键也能正常输入。
- **上屏行为**：选中 V 模式候选会直接提交表里的符号，不经过 OpenCC 简繁转换，不参与用户词典学习，也不会插入智能 emoji / others 候选；候选按表的顺序翻页显示，不受普通候选 48 条池子的限制。

### 智能候选

设置里有“智能候选 emoji 符号”和“智能候选 月份/偏旁/叠字等”两个开关，默认开启。它们只处理当前第一页里精确命中的候选：

- 原来的候选会保留，然后在它后面插入对应的 emoji 或 others 替换项；例如候选中出现“你好”，后面会多出一个“👋”。
- 选中这种替换项时会直接上屏替换后的文本，不会记入用户词典学习。
- 数据来自 `cn_dicts\emoji.txt` 和 `cn_dicts\others.txt`；V 模式下不会插入这些候选。

### 中英文混合输入

设置 → 词库 → 中英文混合输入默认关闭。开启后，服务会额外加载英文词库和中英混输词库（`en_dict.bin`、`cn_en.bin` 以及各双拼方案对应的 `cn_en_*.bin`）：

- 可以直接查英文单词的精确候选和前缀补全，例如 `hello`、`windows`。
- 也能查到 `X光`、`T恤`、`AD钙奶` 这类中英文混排词条。
- 它只是在本地词库里增加候选，不是机器翻译，也不做整段中英文的自动分词或翻译。

### 中文标点与全角英文

- **中文标点**：默认开启，仅在中文模式、Caps Lock 未开启且设置里启用“中文标点”时生效。常用映射包括 `, . ; : ? !` → `，。；：？！`，`[ ]` → `【】`，`\` → `、`，Shift 加数字键输出全角符号；单引号和双引号会按开闭状态交替。组合串里按普通 `'` 是音节边界，Shift+`'` 才是引号。有候选时按标点会先提交当前选中的候选，再接上标点；有原始拼音但没有候选时会提交原始拼音再接标点；没有输入时直接输出标点。
- **全角英文**：`Shift+Space` 切换 TSF 的全角/半角状态。全角字符转换只在英文模式下生效：空格输出 `U+3000`，ASCII 可见字符转成对应的全角字符。中文模式下的标点由“中文标点”单独控制。

### 简繁转换

基于 OpenCC 做**单向简体 → 繁体**转换，不支持繁体转简体。设置里提供五档：

| 设置项 | OpenCC 配置 | 说明 |
| --- | --- | --- |
| 不转换 | 无 | 保持原样 |
| OpenCC 标准繁体 | `s2t` | 标准繁体字形 |
| 台灣正體 | `s2tw` | 台湾正体字形 |
| 香港繁體 | `s2hk` | 香港繁体字形 |
| 台灣正體（轉常用詞彙） | `s2twp` | 台湾正体，并应用常用词汇转换 |

转换会同时作用于候选窗显示和最终上屏，包括普通选词、局部提交、标点辅助上屏和鼠标点击选词。用户词典始终保存未转换的原词；V 模式、Enter 提交原始拼音、切换中英文时的原始缓冲提交以及切换模式时的原始上屏不经过 OpenCC。

### 外观与候选窗

设置窗口是带圆角和自绘标题栏的纯 Win32 / GDI+ 界面，分为常规输入、外观、词库、快捷键、关于五页。修改后立即保存到 `settings.json` 并广播给输入法 DLL，当前组合串和候选窗会跟着刷新，没有“确定 / 取消”这一套。

常规输入页管输入方式、简繁转换、中文标点、智能候选和 V 模式；词库页管 10 组模糊音、用户词典、中英文混合和 49 个专业词库；快捷键页管模式切换和五组翻页开关；关于页放作者和项目链接。

- **皮肤和配色**：内置 9 套预设（暗色墨黑、炭灰、暖咖、墨绿、藏蓝；亮色浅灰、纯白、暖米、墨绿）。也可以选一个自定义主色调，程序会按明暗关系推导出整套配色；开启“跟随系统深浅色”后会跟随 Windows 当前深浅色模式。首次安装会按系统深浅色选一套初始外观，“恢复默认”则回到固定的默认设置。
- **字体和布局**：字体列表读取系统已安装的 TrueType 字体，默认微软雅黑 18 px，字号 12–36 px；候选词数量 3–9 个（默认 5）；紧凑程度分低、中、高三档（默认中）；可切换横排 / 竖排（默认横排）、圆角 / 直角（默认圆角），以及是否显示设置齿轮（默认显示）。
- **实时预览**：外观页带有候选窗实时预览，改皮肤、字体、字号、候选数量、紧凑程度和布局时会及时反映出来。预览里的简繁样例是内置示范文本，重点是展示布局和配色，真实转换效果以候选显示和上屏结果为准。
- **候选窗行为**：候选窗跟随输入光标，自动避开屏幕边缘并限制在工作区内，按显示器 DPI 缩放；放不下的候选会显示成 `+N`。鼠标移到候选上有轻微高亮，左键点击直接上屏，设置齿轮可以打开设置窗口。
- **Emoji 渲染**：彩色 emoji 使用随包携带的 Twemoji Mozilla 字体，通过 DirectWrite 的彩色字体能力渲染，缺失时回退到 Segoe UI Emoji 和系统字体。
- **统一图标**：程序、设置窗口、安装器和卸载器共用同一套多尺寸应用图标。

### 词库、专业词库和用户学习

- **基础词库**：中文、英文和中英混输词库来自 `rime-ice` 子模块。安装时由 `dict_compiler.exe` 编译到版本专属的 `%ProgramData%\PinyinIME\dict\<version>-<buildId>\`，同时把高频多字词编译成 `dict_hotwords.bin`，用于前缀查询；新旧版本各用自己的词库目录，后台服务只加载自身版本对应的词库。
- **49 个专业词库**：来自 `WhybPinyinDict` 子模块，在安装时一起编译。设置 → 词库 → 专业词库里可以勾选 49 个领域的词库，默认开启“游戏”和“计算机科学”；每个复选框修改后立即生效，不需要重新启动服务或重新编译。
- **用户学习**：选择普通候选时按“拼音 + 词语”更新内存权重，当前词加权重，同一拼音下的其它候选衰减；新词初始权重 1000，重复选择每次加 1000，最高 100000，同拼音其它候选每次按 `/4` 衰减。输入过程中不写磁盘，离开输入状态或切换输入法时再合并保存到 `%ProgramData%\PinyinIME\user.dict`。
- **多进程合并**：每个宿主进程各自维护内存中的学习结果，保存时用 `user.dict.lock` 串行化，先读取磁盘上的最新 `user.dict`，合并本进程的净变化和衰减，再用临时文件原子替换，避免多个应用互相覆盖学习结果。V 模式候选、智能替换候选和明确标记为不学习的候选不会写入用户词典。
- **用户词典编辑**：设置里的“用户词典”按钮只是用记事本打开 `user.dict`，没有内置的可视化增删改查表格，也没有运行时热重载。文件格式是每行 `拼音<TAB>词语<TAB>权重`，文件头会注明 v2 格式。手工修改前最好先退出正在使用输入法的应用，避免旧进程退出时把改动覆盖掉。

### 语言栏和状态

输入状态由架构对应的 `PinyinIMETSF*.dll` TSF 语言栏按钮提供，不另起一个重复的托盘图标：

- 指示器图标显示“中”或“英”，Caps Lock 开启时显示“A”。左键点击可以在中英文之间切换（会先提交当前原始缓冲）；Caps Lock 开启时禁止通过图标切换，字母直接交给应用。
- 右键菜单中有“输入方案”子菜单（全拼和七种双拼）、“中文模式”、“英文模式”、“设置”和“反馈”；“反馈”会用默认浏览器打开 GitHub Issues。
- Caps Lock 开启时，“中文模式 / 英文模式”会变灰，Shift / Ctrl 轻按切换也不会触发；`Ctrl+Space` 始终可用，但同样受 Caps Lock 状态影响实际输入。
- `PinyinIME.exe` 是隐藏的设置/反馈助手，首次运行后会写入当前用户的启动项，之后随登录在后台接收语言栏发来的设置/反馈消息；它不负责输入逻辑，也不是第二个输入法指示器。

## 安装与使用

### 安装和升级

正式安装包从 [Releases](https://github.com/whyb/PinYinIME/releases) 下载，文件名形如 `PinyinIME-Setup-vX.Y.Z.exe`。

1. 运行统一安装包 `PinyinIME-Setup-vX.Y.Z.exe`（安装器本体为 x86，可在 x86、x64 和 ARM64 Windows 上运行），按 UAC 提示允许管理员权限。
2. 选择安装目录，默认是 `%ProgramFiles%\PinyinIME`。安装器通过 `IsWow64Process2` 识别目标系统原生架构，从统一安装包中只分发并注册当前系统需要的控制面程序与 TSF/IMM 组件：

| 目标宿主系统 | 需覆盖的宿主进程 | CI 编译目标 | 安装时部署内容 | 注册 / 分发策略 | setup 架构 |
| --- | --- | --- | --- | --- | --- |
| x86 Windows | x86 | `x86` | 原生 x86 控制面程序、`PinyinIMETSFx86.dll`、`PinyinIMEIMMx86.ime` | 仅注册 x86 TSF / COM 与 IMM32 视图 | x86 |
| x64 Windows | x64、x86（WOW64） | `x64`、`x86` | 原生 x64 控制面程序、`PinyinIMETSFx64.dll`、`PinyinIMETSFx86.dll`、`PinyinIMEIMMx86.ime` | 64 位视图注册 x64 TSF；WOW64 视图注册 x86 TSF；IMM32 使用 x86 `.ime` | x86 |
| Windows 10 ARM64 | ARM64、x86（WOW64） | `arm64`、`x86` | 原生 ARM64 控制面程序、`PinyinIMETSFarm64.dll`、`PinyinIMETSFx86.dll`、`PinyinIMEIMMx86.ime` | 64 位视图注册 ARM64 TSF；WOW64 视图注册 x86 TSF；不依赖 ARM64X | x86 |
| Windows 11 ARM64 | ARM64、x64（模拟）、x86（WOW64） | `arm64`、`x64`、`x86`、`arm64x` | 原生 ARM64 控制面程序、`PinyinIMETSFarm64x.dll`、`PinyinIMETSFarm64.dll`、`PinyinIMETSFx64.dll`、`PinyinIMETSFx86.dll`、`PinyinIMEIMMx86.ime` | 64 位共享 TSF 视图注册 ARM64X 混合 PE，同时覆盖 ARM64 与 x64 模拟宿主；WOW64 视图注册 x86 TSF；独立 ARM64/x64 DLL 随包保留 | x86 |
| ARM32 Windows | 历史遗留 | 不纳入 | 不打包 | 不支持；Windows 11 24H2 起已移除 ARM32 支持 | 不适用 |
3. 安装器把程序复制到新的版本目录 `<安装根目录>\versions\<version>-<buildId>`，每次安装（包括同版本修复/重装）都会生成新目录；用户设置和运行数据仍放在 `%ProgramData%\PinyinIME`，编译词库放在 `%ProgramData%\PinyinIME\dict\<version>-<buildId>`。
4. 部署和词库编译完成后先更新 COM / TSF / IMM32 注册与服务计划任务，再启动新版本词库服务并自检，最后才写入卸载项、快捷方式、固定路径 `uninstaller.exe` 和 `install-state` 提交点。新版本不需要先卸载旧版本；旧版本连同其版本词库在确认无进程使用后立即清理，仍被旧进程使用时整体安排到下次重启清理。
5. 正常的安装、覆盖升级、修复、重装和降级都不会结束第三方进程、重启 Explorer 或要求重启。只有稳定路径文件（如系统目录中的 `.ime`、安装根目录下的 `uninstaller.exe`）连改名都无法完成时，才自动进入重启兜底：安装尚未提交，重启前保持旧版本可用，登录/开机时由 SYSTEM 一次性任务完成收尾并删除自身。
6. 升级只更新注册指向的路径，不注销 CLSID、TSF profile 或键盘布局；首次安装会在实际交互用户上下文中注册并启用输入法条目。若无法确定实际交互用户，安装器会跳过用户级操作并提示，不会把 HKCU 写到管理员账户。

安装目录结构：

```text
<InstallRoot>\
  uninstaller.exe
  maintenance\install-state
  versions\<version>-<buildId>\...
%ProgramData%\PinyinIME\
  settings.json, user.dict, logs\...
  dict\<version>-<buildId>\...
```

`settings.json` 和 `user.dict` 的格式在本次重构中不变，因此新旧 DLL 在共存期间都按原有格式读取这些共享数据；旧版本仍可能覆盖它不认识的新设置项，这一点属于跨版本兼容的已知限制。完整设计、状态机与回滚表见 [docs/installer-design.md](docs/installer-design.md)。

`PinyinIME.exe` 只负责设置和维护，不是安装或卸载程序；正式安装、覆盖升级和卸载请运行安装包或卸载程序。

### 常用按键

以下按键都在中文输入模式下工作；V 模式的数字规则见上面的 V 模式说明。

| 按键 | 行为 |
| --- | --- |
| `Ctrl+Space` | 中 / 英文切换，始终启用 |
| 轻按 `Shift` | 中 / 英文切换，默认启用，可在设置里关闭 |
| 轻按 `Ctrl` | 中 / 英文切换，默认关闭，可在设置里开启 |
| `Shift+Space` | 全角 / 半角切换，默认启用；只在英文模式产生全角字符 |
| `Ctrl+Shift+字母` | 在“不转换”和上一次使用的繁体档位之间切换，默认字母是 `H`，可在设置里改成 A–Z 或关闭 |
| `1`–`9` | 选择当前页对应位置的候选；没有候选时按普通数字键处理 |
| `Space` | 上屏当前选中的候选；缓冲为空时交给应用 |
| `←` / `→` | 在组合串里移动光标；光标已经在末尾时再按 `→` 进入候选导航，候选导航里左右键移动选择，最左端再按 `←` 回到组合串编辑 |
| `PgUp` / `PgDn` | 上一页 / 下一页，不换行 |
| `-` / `=` | 上一页 / 下一页，不换行；可在设置里关闭 |
| `,` / `.` | 上一页 / 下一页，不换行；可在设置里关闭 |
| `Tab` / `Shift+Tab` | 下一页 / 上一页，不换行；可在设置里关闭 |
| `[` / `]` | 上一页 / 下一页，不换行；可在设置里关闭 |
| `Enter` | 有输入时提交去掉分词符后的原始字母，不走候选，也不做 OpenCC 转换 |
| `Esc` | 取消当前组合并隐藏候选窗 |
| `Backspace` / `Delete` | 删除组合串光标前 / 后的字符；缓冲为空时把按键交给应用 |
| `'` | 在组合串里切换显式音节边界；不在开头或末尾生效 |
| `;` | 微软、搜狗、紫光双拼里在能合法补成 `ing` 时作为韵母输入 |
| 鼠标 | 移到候选上高亮，左键上屏；点击设置齿轮打开设置窗口 |

`Shift` 和 `Ctrl` 必须是单独轻按，和其他键组合时不算切换；中英文切换热键会先提交当前原始缓冲，不做候选选择或 OpenCC 转换。Caps Lock 开启时中英文切换热键会被屏蔽。页码到达边界后不会循环，所有翻页键都以当前确实有候选为前提；其中 `- / =`、`, / .`、`[ / ]` 在 Caps Lock 开启时不会翻页，`PgUp/PgDn` 和 `Tab` 不受此限制。候选窗不支持用上下键选词、鼠标滚轮翻页或右键菜单。

### 卸载

可以从 Windows 设置里的“应用和功能 / 安装的应用”中卸载，也可以使用开始菜单里的“卸载极简拼音输入法”快捷方式（安装目录里也有 `uninstaller.exe`）。

卸载程序先注销 COM / TSF / IMM32（阻止新进程继续加载旧组件），再停止本产品的词库服务、删除计划任务，随后移除快捷方式、各版本目录、`.ime` 和安装根目录。安装被破坏、缺少 `PinyinIME.exe` 时仍可卸载；卸载中断后再次运行会从 `maintenance\install-state` 继续，并且不会再次询问是否保留用户数据。

界面中的“保留用户设置和词库”默认勾选：勾选时只删除程序文件和版本词库目录，保留 `settings.json`、`user.dict` 与日志；取消勾选才会删除 `%ProgramData%\PinyinIME` 下的用户数据。卸载器不会强制结束第三方程序：仍被占用的文件会先改名到唯一名称，再延迟到下次重启删除；卸载完成页会提示“已卸载，残留文件将在下次重启时清除”，不强制也不催促重启。卸载后即使尚未重启，也可以直接重新安装。

静默模式：

```cmd
uninstaller.exe /S          :: 默认保留 settings.json 和 user.dict
uninstaller.exe /S /PURGE   :: 同时删除用户设置和词库
```

返回码：`0` 表示完全成功，`3010` 表示逻辑上卸载成功但仍有文件待下次重启清理，`1` 表示失败。


## 实现概览

```text
宿主应用进程（Chrome、Edge、记事本、UWP 应用等）
├─ PinyinIMETSFx64.dll / PinyinIMETSFx86.dll
├─ PinyinIMETSFarm64.dll / PinyinIMETSFarm64x.dll
│  ├─ TSF 文本服务 / 组合串与按键处理
│  ├─ InputSession / 解码器 / 候选排序 / 局部提交
│  ├─ OpenCC / 中文标点 / V 模式 / 智能候选
│  └─ CandidateWindow + IPC Client
└─ 32 位旧游戏进程
   └─ PinyinIMEIMMx86.ime
      ├─ ImeToAsciiEx / HIMC COMPOSITIONSTRING + CANDIDATEINFO
      ├─ InputSession / 解码器 / 候选排序 / 局部提交
      └─ IPC Client（x86 -> 原生词库服务）
                         │ 共享内存查询，50 ms 超时
                         ▼
SYSTEM：计划任务 "PinyinIME Dict Service"
└─ PinyinIMEDictService.exe
   ├─ 单实例互斥 + IPC 查询循环
   ├─ BinaryDictReader / HotWordCache / 混合词典
   └─ %ProgramData%\PinyinIME\dict\<version>-<buildId>\ 下的只读词典
```

- `PinyinIMETSF*.dll` 跑在宿主应用进程里，负责 TSF 交互、候选生成、候选窗、学习、简繁转换和 V 模式；Windows 按宿主进程架构从对应注册表视图加载正确 DLL，Win11 ARM64 的 64 位共享视图由 `PinyinIMETSFarm64x.dll` 同时覆盖原生 ARM64 和 x64 模拟宿主。热路径上不访问网络，也不在每次按键时写磁盘；共享内存 IPC 最多等 50 ms，服务没响应时回退为空候选，不把宿主应用卡死。
- `PinyinIMEDictService.exe` 由 SYSTEM 计划任务在开机时启动，建立全局共享内存查询服务，加载当前 generation 的词库；服务启动时会校验词典清单、清理旧 generation，并在延迟安装待确认时先验证文件指纹和词典版本，验证不过不会带着半套文件启动。
- `PinyinIME.exe` 是设置与维护助手，设置窗口、恢复默认、关于页面和反馈入口都在这里；正式安装器、卸载器和后台服务由安装流程分别部署。
- `dict_compiler.exe` 把 `rime-ice` 和 `WhybPinyinDict` 的源数据离线编译成 v3 词典、热词缓存、英文/中英混输词典和专业词库。服务通过 `.dict-manifest` 原子指向新 generation，不会原地覆盖已经被映射的 `dict.bin`。
- 安装器、卸载器和设置窗口都是原生 Win32 程序；安装器自己携带压缩 payload，不依赖 Inno Setup、NSIS、Electron 或 Qt 运行时。安装/升级采用“部署新版本目录 → 切换注册 → 清理旧版本”的事务流程，不结束第三方进程，也不在覆盖安装中调用卸载流程；只有稳定路径文件无法改名时才进入 SYSTEM 重启收尾兜底。安装事务、文件原语、卸载和恢复状态都记录在受保护的 `maintenance\install-state` 中，旧 `%ProgramData%\PinyinIME\install-state.ini` 只作为不可信遗留物清理。

## 从源码构建

### 环境要求

- Windows 10 / 11（x86 / x64 / ARM64 目标均可由 x64 主机交叉构建）
- Visual Studio 2022 17.11+，安装“使用 C++ 的桌面开发”工作负载、Windows 10/11 SDK，以及 **MSVC v143 ARM64/ARM64EC 生成工具**
- CMake 3.27+（需要支持 Visual Studio `-A ARM64EC` 与 ARM64X 链接重放）
- Python 3.10+（构建时运行资源拷贝和打包脚本）
- Git

三个第三方目录都以 Git submodule 固定版本引入：`rime-ice`、`opencc`、`WhybPinyinDict`。不要只下载源码 ZIP 而漏掉 submodule。

### 获取源码

```cmd
git clone --recursive https://github.com/whyb/PinYinIME.git
cd PinYinIME
```

已有仓库的话先补全子模块：

```cmd
git submodule update --init --recursive
```

### 构建和打包

在 VS2022 Developer Command Prompt 里直接运行仓库根目录的 `build.bat`，它会依次交叉构建 x86、x64、ARM64 和 ARM64X，合并统一 payload，并用 x86 安装器基座生成唯一安装包：

```cmd
build.bat
```

对应脚本为 `tools\build_matrix.py`。如果只需要单独构建某一架构，可按现有 CMake 方式配置：

```cmd
cmake -S . -B build\arch\x64 -G "Visual Studio 17 2022" -A x64
cmake --build build\arch\x64 --config Release --target stage_package
```

`package_installer` 只在 x86 配置中定义，且要求先由 `build_matrix.py` 或 CI 生成 `PINYINIME_UNIFIED_STAGE` 目录。正式安装包统一输出为 `build\package\PinyinIME-Setup-v<version>.exe`，不再分别发布 x64/x86/ARM64 安装包。

常见产物：

| 产物 | 说明 |
| --- | --- |
| `build\arch\x86\Release\PinyinIMEIMMx86.ime` | 独立 x86 传统 IMM32 输入法组件 |
| `build\arch\x86\Release\PinyinIMETSFx86.dll` | x86 TSF 文本服务 DLL |
| `build\arch\x64\Release\PinyinIMETSFx64.dll` | x64 TSF 文本服务 DLL |
| `build\arch\arm64\Release\PinyinIMETSFarm64.dll` | ARM64 TSF 文本服务 DLL |
| `build\arch\arm64ec\Release\PinyinIMETSFarm64x.dll` | ARM64/ARM64EC 混合 ARM64X TSF DLL |
| `build\arch\<arch>\Release\PinyinIME.exe` 等 | 对应架构的 PinyinIME / Service / Compiler / Uninstaller 控制面程序 |
| `build\arch\x86\installer_base\installer_base.exe` | x86 安装器基座（尚未附加 payload） |
| `build\package\unified_stage\` | 合并后的统一安装 payload |
| `build\package\PinyinIME-Setup-v<version>.exe` | 唯一发布安装包，版本号取自根目录 `VERSION` |

开发或测试时需要单独编译一份中文词典，可以直接调用编译器：

```cmd
build\arch\x64\Release\dict_compiler.exe build\arch\x64\Release\cn_dicts build\arch\x64\Release\dict.bin --max-chars 16 --phrase-min-freq 500 --hotwords 150000
```

正式安装时不需要手工跑这条命令。安装器会在部署新版本目录之后、切换注册之前调用目标版本自己的 `PinyinIME.exe --maintenance-compile-dict`，把词库编译到 `%ProgramData%\PinyinIME\dict\<version>-<buildId>\`，并校验 `.dict-manifest`；后台服务只加载本版本目录对应的词库，不会在启动时修改共享目录。

### 测试

先完成一次 Release 构建，然后在仓库根目录运行：

```cmd
test\run_test.bat
```

脚本会构建并启动隔离的测试服务和测试客户端，跑 IPC、双拼、候选策略、设置、主题、词库编译、混合输入、文件替换原语（`test_file_operations`）、版本路径、`install-state` 格式 2、安装事务失败注入回滚/恢复（`test_install_transaction`）、卸载流程和 IPC 断连按键放行等回归测试。独立的 Win32 IMM32 测试宿主位于 `test\test_imm32_ime.cpp`，会加载 `PinyinIMEIMMx86.ime`，使用真实 HIMC 和真实 EDIT 文本框验证组合串、光标、候选列表、翻页、数字选择、提交、取消、焦点切换、多上下文隔离及 IPC 断开恢复。GitHub Actions 使用 `x86` / `x64` / `arm64`（含 ARM64X 链接）矩阵，检查 OpenCC / rime-ice / WhybPinyinDict 资源、运行架构分发测试与对应架构回归测试，并校验统一 payload 中每个 PE 的机器类型。涉及真实 TSF 注册、ARM64/ARM64X 实机加载、真实进程占用下改名失败的回调重启兜底、Windows 重启后的自动收尾、标准用户提权和候选窗实际显示的部分，仍需要在对应 Windows 硬件/桌面虚拟机中手动确认。

## 目前不包含

把边界写清楚，省得下载之后才发现不是自己想要的：

- 没有联网、遥测、自动更新、云同步、广告或捆绑安装；“反馈”和项目链接只会在你主动点击时打开默认浏览器。
- 没有通用机器翻译，也不做繁体转简体。简繁转换只支持简体 → 繁体；中英文混合输入只是本地词典候选，不是中英文翻译器。
- 没有 U 模式，也没有通用编辑距离、键盘邻键或英文拼写纠错。V 模式里的 `vbh` 是笔画符号表；模糊音也只按设置里的十组规则工作。
- 设置里的“用户词典”不是内置的增删改查表格，而是用记事本打开 `user.dict`；手工改动没有运行时热重载。
- 候选窗不支持上下键选词、鼠标滚轮翻页或右键菜单；候选翻页使用前面列出的键盘按键，鼠标只负责悬停、点击选择和点击设置齿轮。

## 致谢

这个项目能跑起来，主要靠下面这些开源项目和数据。其中 `rime-ice`、`OpenCC`、`WhybPinyinDict` 是仓库里的 Git submodule，许可证原文分别在 `rime-ice/LICENSE`、`opencc/LICENSE`、`WhybPinyinDict/LICENSE`；OpenCC 自带的 marisa-trie、darts-clone 等许可见 `opencc/deps/*`，Twemoji 的声明在 `assets/TWEMOJI_LICENSE.md`。各自许可证仍归原作者所有：

- [rime-ice（雾凇拼音）](https://github.com/iDvel/rime-ice)（GPL-3.0-only）：提供中英文基础词库、中英混输词表、V 模式符号表以及 `emoji.txt` / `others.txt`。
- [OpenCC](https://github.com/BYVoid/OpenCC)（Apache-2.0）：提供简体到繁体的转换能力和 `s2t` / `s2tw` / `s2hk` / `s2twp` 四套配置；本项目将它静态链接进 `PinyinIMETSF*.dll` 和 `PinyinIMEIMMx86.ime`。
  - [marisa-trie](https://github.com/s-yata/marisa-trie)（BSD-2-Clause OR LGPL-2.1-or-later）：OpenCC 的 OCD2 词典后端。
  - [darts-clone](https://github.com/s-yata/darts-clone)（BSD-2-Clause）：OpenCC 保留的旧版 Darts 词典兼容实现。
  - [RapidJSON](https://github.com/Tencent/rapidjson)（MIT）：OpenCC 解析配置和 Schema 使用的 JSON 库。
- [Twemoji Mozilla](https://github.com/mozilla/twemoji-colr)（字体工程代码 Apache-2.0；内嵌的 Twemoji 图形 CC-BY-4.0）：候选窗彩色 emoji 字体，版
- [WhybPinyinDict](https://github.com/whyb/WhybPinyinDict)（GPL-3.0）：提供 49 个专业领域 TSV 词库。本为 v0.7.0；声明文件在 `assets/TWEMOJI_LICENSE.md`。

构建期还会用到 [CMake](https://cmake.org/)（BSD-3-Clause）、[Python](https://www.python.org/)（PSF-2.0）、Visual Studio / MSVC 和 Windows SDK（Microsoft 许可条款）；它们只用于开发、构建和打包，不会作为安装后的运行时依赖分发。

## 许可证

本项目本身按 [GNU General Public License v3.0](LICENSE)（GPL-3.0）发布。你可以使用、修改和再分发，分发修改后的版本时需要继续按 GPL-3.0 提供对应源代码。第三方组件继续保持各自许可证，具体见上面的致谢。
