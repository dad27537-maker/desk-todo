# DeskTodo

DeskTodo 是一款原生 Windows 桌面整理工具。它用可移动、可缩放的“格子”收纳桌面文件，并集成游戏容器、截图标注、OCR、局域网快传、番茄时钟、Todo 和黑洞动态效果。

## 桌面格子与收纳

DeskTodo 使用 [DeskBox](DeskTodo.Next/WidgetHost) 的 WinUI 3 文件格子、拖放、目录监视、整理工作台与设置。基于 [c815bf3](https://github.com/Tianyu199509/DeskBox/tree/c815bf361fbb6599d71006c7b9aa46c0f02f25a6)。C++ 主程序提供桌面图标布局、游戏容器、桌面时钟、截图翻译、局域网传送、番茄钟和待办等工具。两个进程共用一个托盘入口。

- 从 **DeskTodo.Next.exe** 启动。保持发行目录完整，包括 `Widgets`、`ocr` 和 `translation`。切换版本前先正常退出旧程序。
- 旧版普通格子首次迁移时，程序沿用已选的收纳位置。尚未选择时会提示选取目录，并创建 **DeskTodo 收纳**。取消会中止本次迁移和启动。后续在托盘 **文件保存位置与迁移** 调整路径。
- 迁移会改变个人桌面文件的实际路径。跨盘迁移会在桌面上一级的 **DeskTodo 迁移备份** 保留恢复副本。已有映射继续指向原目录。无法安全移动的外部引用和受保护项目尽量创建快捷方式。退出软件后，已收纳文件仍留在收纳目录。
- 迁移交接清单保存在 `%APPDATA%\DeskTodo.Next\file-widgets.pending.json`，格子配置保存成功后归档为 `file-widgets.imported.json`。格子布局、标签组和收纳历史由 `%LOCALAPPDATA%\DeskTodo.Next\Widgets` 管理。托盘的**备份全部布局**保存桌面图标、游戏、时钟、格子及分屏位置。还原会匹配现有格子，不会改变文件保存路径或恢复已删除文件。旧版布局备份仍可还原桌面图标、游戏及时钟位置。完整组件数据另用设置中的数据备份。
- 文件拖放沿用 DeskBox 的移动、复制及特殊介质保护规则。资源管理器中的映射根目录与系统桌面之间保留原有的默认移动辅助，Ctrl 可请求复制。系统权限、特殊介质、未识别的标签页和落点可能影响实际操作。
- 文件整理、搜索、组件库、标签组、堆栈和自定义组件使用同一个格子界面。托盘 **桌面工具设置** 提供原有工具的设置。
- 首次导入会转换旧格子的名称、位置、尺寸、锁定、折叠、视图、手动顺序及可匹配的分类规则。保留旧格子的颜色、透明度和独立吸附模式。首次迁移时导入有记录的上次整理路径，仅能核对文件身份且原位置未占用时才允许撤销。先前已完成迁移的格子会从归档补齐属性，旧记录仅供查看。迁移完成后请使用新版入口，避免旧版自启动继续读取已交接的配置。

托盘左键切换格子，右键打开菜单。**整理桌面**可预览并逐项选择，**一键整理桌面**确认后按当前规则执行。文件夹默认不自动收纳，配置文件夹规则后才参与匹配。

## 文件管理

从托盘右键选择 **文件管理**，或在格子空白处、子文件夹上右键选择 **在文件管理中打开**。双栏窗口使用现有 WinUI 进程，按需调用 [RustyFiles v1.3.3](https://github.com/gelenmedya/rustyfiles/releases/tag/v1.3.3) 的 Rust 文件引擎。

- 左栏从桌面或指定格子开始，右栏从收纳目录开始。地址栏旁的文件夹按钮可切换到已有格子、个人目录和驱动器。更多菜单可将当前目录映射为桌面格子。
- 在一栏选择文件或文件夹，点击 **复制** 或 **移动**，确认另一栏的目标路径。更多菜单支持新建文件夹、重命名和删除。操作会改变磁盘内容，删除时请留意系统对不支持回收站的驱动器的提示。
- 双击 ZIP、RAR、7z、TAR、ISO 等浏览，选包或包内项目后使用 **解压到另一栏**。未选中包内项目时解压整个包。支持密码输入、分卷和包内编辑，RAR 只读和解压。
- **更多 → 文件工具** 可批量改名、按规则整理、撤销重做、创建副本或粘贴为新文件。**Shift+F2** 比较两栏。更多菜单还提供空间分析、查重、转换格式、收藏、标签、暂存、照片视图和预览窗格。
- **标签与会话** 可固定、命名标签，保存并恢复多标签双栏目录。**F3 / 全盘** 搜索本地固定盘文件名，支持 `*` 和 `?`，每盘最多显示 200 项。首次逐盘建索引，后续优先按 NTFS 变更日志更新。
- 双栏本地复制支持限速、暂停、继续和校验。同名冲突、网络路径或特殊介质等情形沿用系统传输。**更多 → 网络与传输** 提供 HTTPS 下载队列、FTP/SFTP 连接和 Ferry 附近传输。原有局域网快传、格子和多屏功能继续使用原入口。
- 按住 **Shift** 点击列头追加排序条件。可按类型分组选择文件。空间分析完成后可在树图上选中目录，或在原列表按已计算的文件夹大小排序。
- **更多 → 桌面与插件** 支持从保留的文件夹重建格子，包含系统托盘、通知中心和家庭版兼容预设。可分别启用文件夹和驱动器接管、Win+E、全局 DirectLook、多屏 Dock、任务栏模式和兼容的第三方打开与保存对话框，也可以管理插件和主题。系统级选项默认关闭。切换版本或删除原目录前，先关闭接管并正常退出。Windows 登录 Shell 菜单可导出部署与恢复配置，家庭版保留 Explorer。通知中心可清除已读记录。第三方文件名框中按 Enter 使用左栏，按 Esc 返回原应用。详见[部署和恢复](docs/rustyfiles-integration.md#登录-shell-的部署和恢复)。
- **更多 → 视图与预览** 可选择 Git 状态列、下级分栏、纵向列表或照片墙。Git 在可信目录确认后按需运行，按 F5 更新。
- 文件工具全部从 DeskTodo 的 WinUI 窗口进入。网络和转换按需启动后台进程，不打开 RustyFiles 独立窗口。配置和索引位于 `%LOCALAPPDATA%\DeskTodo.Next\Widgets\DeskTodo.Next\RustyFiles`。详见[功能范围与验证方法](docs/rustyfiles-integration.md)。
- **Ctrl+T / Ctrl+W** 新建或关闭标签，**F6** 切换双栏，**Ctrl+L** 输入地址，**Ctrl+F** 筛选，**F5** 刷新，**Backspace** 返回上级。选中一个项目按 **空格** 看预览，支持本地图片、文本片段、PDF 首页等格式。

## 构建

使用 PowerShell 7 执行 `./build-managed.ps1` 可编译到 `D:\DeskTodo-Tests\build\Release`。编译中间文件和测试数据均放在 D 盘独立临时目录，脚本退出时自动清理。D 盘不可用时脚本会停止。首次构建需要联网下载并核验 RustyFiles 源码、Windows 便携包和依赖。请保留完整的 `Widgets/RustyFiles` 目录。[RustyFiles MIT 许可证](DeskTodo.Next/RustyFiles/LICENSE.rustyfiles)。

执行 `./build-managed.ps1` 可生成 `D:\DeskTodo-Tests\build\Release`，需要 Visual Studio C++、Windows SDK、CMake、.NET SDK 10.0.404 或同补丁系列后续版本、Rust MSVC 工具链和 PowerShell。普通 `./build.ps1` 也会发布所需格子界面。仅编译 C++ 可用 `-NativeOnly`。当前未签名目录版不安装 Shell 扩展或注册 MSIX。源文件说明和许可证见 [DeskBox 声明](DeskTodo.Next/third_party/DeskBox/NOTICE.txt) 和 [GPL v3](DeskTodo.Next/third_party/DeskBox/LICENSE)。

## 2026-11-23 截图翻译更新

- **直接贴译**。按 **Ctrl + Alt + T**，拖动框选并松开，译文就绪后会自动显示在选区。也可以在普通截图中选好区域后按 **T**。按 **空格** 对照原图，按 **Esc** 取消或关闭，右键可打开完整翻译对照。
- **逐行对齐**。译文根据原字位置排版。放不下或需要核对的行保留原文，整张都无法贴合时用可滚动的选区阅读框显示完整译文。
- **在线与离线引擎**。支持 Google、MyMemory、DeepL 官方 API 及七种语言的离线互译。离线模型已加载时，本机同一组 12 条短句从约 1.08 秒降至 0.22–0.28 秒，单独测量翻译阶段。[验证记录](docs/translation-upgrade-2026-11.md)

## 2026-11-04 全项目审核

本轮覆盖当前原生主工程、构建与测试脚本，以及早期 Lua 示例。修复截图交互、桌面图标批量恢复、空布局持久化、文件覆盖保护、组件计时与窗口恢复、命令参数校验和黑洞空入口等问题。详细范围、回归结果与尚未验证的场景见[全项目审核记录](docs/full-code-review-2026-11-04.md)。

在项目根目录执行 `./build.ps1` 构建主程序，执行 `./test.ps1` 构建并运行自动回归；已有测试程序时可用 `./test.ps1 -SkipBuild`。涉及 Shell、剪贴板和回环网络的测试需要正常 Windows 桌面环境。

## 2026-10-27 更新

- 修复普通文件夹、快捷方式拖到第二屏后偶尔弹回的问题：已恢复的图标不再重复写入旧位置，原生桌面拖动结束后及时保存新落点。
- 修复第二屏关闭、重开时旧恢复任务覆盖新布局的问题；临时投射到主屏的坐标不会覆盖离线屏幕锚点。
- 改进负坐标、混合 DPI 和不同屏幕高度下的跨屏边界处理，避免格子被错误拉回另一块屏幕。
- 文件夹实际搬移和 Shell 图标提取在后台执行；普通格子继续仅做逻辑归组。
- 减少起拖和桌面巡检造成的闪烁，并为目录自包含、源目录清理失败及 OLE 拖放完成协议补充保护。
- 正式程序统一使用 `DeskTodo.Next\build\Release\DeskTodo.Next.exe`；更新后从该路径启动即可。
- Release 自动回归共 210 项检查，另有逻辑格子回归，全部通过。真实硬件断电、扩展坞重连和帧耗时仍需在目标设备验收。

## 功能概览

### 桌面格子

- 从格子拖出文件时，只定位这次拖出的图标。落点被占用时，在同一屏幕寻找最近的空位。日常拖入、拖出和格子间移动不会触发整列补位，也不会主动刷新整个桌面目录。
- 启动时，程序等待格子收纳完成和桌面连续两次采样稳定，再对收纳了桌面文件的显示器按列补位。系统图标、格子和已记录的手动摆放位置优先保留。旧版布局没有手动摆放标记，首次升级时可能调整这些位置。
- 当至少三个图标、且不少于可比较图标的一半连续两次出现相同的非拖动位移时，程序会尝试修复受影响屏幕的布局。显示器热插拔只恢复偏离原位的图标，保留正常间距。
- 托盘菜单的 **分屏排齐桌面图标** 会重新排列普通图标，包括手动摆放的图标。如需保留当前排布，请先使用 **备份桌面布局**。开启 Windows 桌面“自动排列图标”时，程序会跳过自动补位。

- 创建、重命名、移动、缩放、折叠、锁定和解散多个格子。
- 支持图标视图与列表视图，可按名称或类型排序，也可在格子内搜索。
- 文件、文件夹、快捷方式和程序可以在桌面与格子之间自由拖入、拖出。
- 通过 Shell 桌面视图管理逻辑归组，不为普通项目额外生成 `.lnk`，源文件与文件夹保留真实路径。
- 旧版曾搬入私有格子目录的项目会在无同名冲突时安全迁回真实桌面路径；冲突或移动失败时保留原文件，绝不覆盖。
- 自动处理同名文件和文件夹，避免格子项目与桌面新建项目发生名称冲突。
- 支持文件夹映射：直接显示指定目录内容，不移动原目录文件。
- 支持布局吸附、辅助线、网格排列、滚动和多显示器相对坐标。
- 按显示器稳定标识保存 96-DPI 相对锚点；显示器临时关闭时保留离线格子位置，重连后恢复到原屏幕，兼容混合 DPI。
- 多显示器热插拔采用稳定拓扑确认和分批恢复机制：Windows 临时投射到主屏的图标不会覆盖离线显示器的原布局，显示器重新连接后会按屏幕特征恢复位置。
- 热插拔恢复期间会冻结当前拖动使用的显示器拓扑，避免坐标系中途变化导致吸附线消失、位置跳动或拖动卡顿。
- 布局可备份为 `.bak` 文件并按需还原。

### 截图、贴图、OCR 与多语言翻译

- 任意区域框选，支持取消、贴图、保存 PNG、复制到剪贴板。
- 框选后可拖动四角或四边调整大小，使用移动工具拖动选区内部可移动位置。
- 点击“保存”或按 `Ctrl + S` 可选择保存文件夹和文件名；取消保存后可继续调整和标注，本次运行内记住上次成功保存的文件夹。
- 画笔、箭头、文字、矩形框标注。按住 Shift 可画水平线、竖线或正方形。文字输入时按 Shift + Enter 换行，按 Enter 确认，切换工具时自动保留文字。
- 按 Ctrl + Z 撤销、Ctrl + Y 重做。点工具栏右端的对勾完成并复制，也可在移动模式下双击选区复制。
- 可分别设置标注粗细、字体、字号和颜色。
- 工具栏使用图标显示，鼠标悬停时显示中文功能提示。
- 优先使用本地 PP-OCRv6 medium 模型识别文字，支持中文、英文及混排；模型不可用时自动使用 Windows OCR。
- 对小尺寸文字自动放大并保留笔画细节，处理深色背景和低对比度，保留多行文字的换行。
- 识别在后台运行，截图界面保持响应，按 Esc 可取消；识别成功后复制文本并打开结果窗口。
- 支持 LaTeX 识别结果窗口（由 OCR 文本转换，不是专用公式识别模型）。
- 可同时保留多张贴图。每张贴图都支持拖动、滚轮缩放、恢复原始大小、复制、另存为和关闭。
- 框选后点击工具栏的“文A”截图翻译按钮，可自动识别源语言，选择中文、英文、日文、韩文、法文等 22 种目标语言，查看截图预览及原文/译文对照并复制译文。
- 截图翻译在 DeskTodo 内独立实现：本地 OCR → 文字翻译 → 原译文对照，不依赖安装或调用有道词典、有道云。支持 Google、MyMemory、DeepL 官方 API 和多语言离线模型；Google / MyMemory 无需密钥，DeepL 在“引擎设置”中填写 API 密钥；仅识别出的原文会发送给所选翻译服务，截图本身保留在本机。
- 原文可以修改或粘贴；支持交换语言、复制原文/译文/双语对照。切换目标语言或翻译引擎会复用当前原文；切换源语言会使旧 OCR 缓存失效，但保留你编辑或粘贴的文字，点击“重新识别”可重新读取截图。识别成功但联网失败时仍保留原文；取消和关窗后旧结果不会写回。
- 本地 PP-OCRv6 medium 支持中简繁、英文、日文和多种拉丁文字。韩文、俄文、阿拉伯文等其他源语言使用对应 Windows OCR 语言包；未安装时会提示安装，也可以直接粘贴原文翻译。22 种翻译语言不代表所有系统均已安装对应 OCR 包。
- 在线翻译受网络与服务限制：Google 使用其免密钥客户端接口，服务地址或限制可能变化；MyMemory 使用[公开查询 API](https://mymemory.translated.net/doc/spec.php)，匿名额度目前为[每日 5000 字符](https://mymemory.translated.net/doc/usagelimits.php)，长文本按 UTF-8 字节边界分段。引擎不可用时可手动切换。离线语言包在首次准备后可以断网使用，源码构建运行 `DeskTodo.Next/setup-translation.ps1` 准备运行时和模型，分发时保留 EXE 旁的 `translation` 目录。

- 翻译会批量处理 OCR 文本、复用 HTTP 连接并缓存最近的译文。DeepL 同批处理至多 50 个区域，并接收截图中的文字作为上下文。
- 选区位于同一个源窗口时，贴译可随窗口平移。打开贴译前检测到页面滚动、被遮挡或布局改变时，会提示重新截图。

### 局域网快传

- 电脑端显示二维码和临时访问地址，手机扫描后即可在浏览器选择文件。
- 支持图片、视频、文档等任意文件以及多文件连续上传。
- 电脑点击“发送到手机”多选文件，或将文件拖入快传窗口；手机网页自动显示文件列表，点击即可下载。
- 支持双向文本互传：手机在扫码网页粘贴文字并点击“发送到电脑”，电脑可预览并点击“复制手机文本”；电脑复制文字后点击“发送剪贴板到手机”，手机网页自动显示，可一键复制。
- 文本发送由手动点击触发，单次最多 1 MB，支持中文、表情和多行内容；收到的文字不会自动覆盖剪贴板。“清空文本”或关闭快传窗口会清空本次收发内容。
- 部分手机浏览器会限制局域网 HTTP 页面的剪贴板权限；一键复制不可用时，可在接收文本框中长按、全选并复制。
- 手机下载保留原文件名，支持中文名称和大文件；下载进度可在浏览器下载列表查看，电脑端同时显示发送进度。
- 发送列表可随时清空，关闭快传窗口后自动清空；仅所选文件可供手机下载。文件夹请先压缩后发送。
- 手机端和电脑端均显示传输进度。
- 可修改接收目录，也可直接打开接收文件夹。
- 默认接收目录为 `%USERPROFILE%\Downloads\DeskTodo 快传`。
- 服务仅在快传窗口使用期间运行，并使用随机令牌限制访问。

> 局域网快传使用本机 HTTP 服务，请只在可信任的家庭或办公局域网中使用。首次启动时 Windows 防火墙可能请求网络访问权限。

### 黑洞动态效果

- 使用项目内的 Direct3D 11 渲染后端，通过独立渲染进程叠加在桌面和其他软件上；不再调用参考仓库中的空入口。
- 黑洞会产生引力透镜、吸积盘、光束、多普勒和 Bloom 效果。
- 支持在各显示器工作区之间切换，并按平滑轨迹移动。
- 支持“始终显示”和“空闲检测”两种模式。
- 内置多种预设，并可调整色温、倾角、旋转、半径、不透明度、亮度、曝光、速度等参数。
- 设置保存后可再次启动使用，也可以从托盘菜单立即关闭效果。

### 设置中心与桌面组件

- 设置中心按多屏工作区和 DPI 自动缩放，包含以下页面：
  - 基础设置
  - 桌面整理
  - 桌面搜索
  - 组件
  - 截图与贴图
  - 局域网快传
  - 关于
- 可设置开机启动、备份/还原布局。
- 桌面搜索优先查找 `E:\Everything\Everything.exe`，同时兼容 Everything 的标准安装路径；未找到时使用 Windows 搜索。
- 内置番茄时钟、游戏容器和增强 Todo List；Todo 支持优先级、到期日、逾期提示和智能排序，状态会在重启后恢复。
- 番茄时钟支持自定义大小；拉伸窗口时标题、计时数字、进度条、按钮和交互区域会同步缩放，尺寸变化后会完整重绘，避免控件残影和重复显示。
- 游戏容器可收纳一个 `.lnk`、`.url` 或 `.exe` 启动项，并以大卡片方式双击启动。
- 软件为单实例运行，重复启动会把命令发送给已经运行的实例。

## 系统要求

- Windows 10 或 Windows 11 x64
- 支持桌面合成的显卡驱动
- 构建时需要 Visual Studio 2022 或 Visual Studio 2026：
  - “使用 C++ 的桌面开发”工作负载
  - MSVC x64 工具链
  - Windows 10/11 SDK
  - CMake 3.15 或更高版本
- PP-OCRv6 离线识别不依赖系统语言包；Windows OCR 后备引擎需要系统安装相应语言包
- Everything 为可选依赖

## 获取源码

仓库保留黑洞参考子模块；如需一并查看参考资料，可以初始化子模块。当前主程序构建不依赖其中的占位实现：

```powershell
git clone --recurse-submodules https://github.com/dad27537-maker/desk-todo.git
cd desk-todo
```

已有工作区可执行：

```powershell
git submodule update --init --recursive
```

托盘左键切换格子，右键打开菜单。**整理桌面**可预览并逐项选择，**一键整理桌面**确认后按当前规则执行。文件夹默认不自动收纳，配置文件夹规则后才参与匹配。

## 构建

启用高精度离线 OCR，先执行一次：

```powershell
.\DeskTodo.Next\setup-ocr.ps1
```

脚本会下载固定版本的 ONNX Runtime、OpenCV 和 PP-OCRv6 medium 检测/识别
模型并校验 SHA256，存放在被 Git 忽略的 `DeskTodo.Next\deps\ocr` 下。
首次准备需要联网；实际识别完全在本机进行，不上传截图。

离线模式默认安装简体中文、英语、日语、韩语、法语、德语和西班牙语。英语与其他六种语言双向直译，其余组合经英语在本地转译。两步转译可能累积术语误差。请在配置 CMake 前执行以下命令。

```powershell
.\DeskTodo.Next\setup-translation.ps1
```

构建会将模型和运行时复制到 `Release\translation`。分发时将该目录和 EXE 一起保留，启动后在截图翻译窗口选择“离线多语言”。已有运行时可用 `-ModelsOnly -Languages ja,ko` 增装日语和韩语，重新构建后生效。

Visual Studio 2026：

```powershell
cmake -S .\DeskTodo.Next -B .\DeskTodo.Next\build `
  -G "Visual Studio 18 2026" -A x64
cmake --build .\DeskTodo.Next\build --config Release --target ALL_BUILD -- /m
```

Visual Studio 2022 用户将生成器改为：

```text
Visual Studio 17 2022
```

主程序生成在：

```text
DeskTodo.Next\build\Release\DeskTodo.Next.exe
```

构建结束后，黑洞着色器、预设和运行资源会自动复制到 `Release` 目录。请保留这些资源与 EXE 的相对位置。
启用 PP-OCRv6 后，构建也会生成 `Release\ocr`，分发程序时需同时保留这个目录
（模型、原生 DLL 及许可证，约 210 MB）。未准备离线模型的源码构建会使用增强后的 Windows OCR。

## 运行

```powershell
.\DeskTodo.Next\build\Release\DeskTodo.Next.exe
```

首次正常启动会更新桌面上的 `DeskTodo 启动.lnk`，快捷方式指向当前运行的正式 EXE。

程序主要通过格子标题栏、设置中心和系统托盘菜单操作。托盘菜单提供刷新、新建格子、新建游戏容器、一键整理、显示/隐藏、锁定、截图、文件传送、布局备份/还原、黑洞开关和退出。

## 快捷键

| 快捷键 | 功能 |
| --- | --- |
| `Ctrl + Shift + N` | 新建格子 |
| `Ctrl + Shift + L` | 锁定或解锁全部格子 |
| `Ctrl + Shift + A` | 开始截图 |
| `Ctrl + Alt + T` | 框选后直接贴译，贴译中再次按下可切换原图 |
| `Ctrl + Shift + F5` | 刷新格子 |
| `Ctrl + Shift + Q` | 退出 DeskTodo |
| `Ctrl + Alt + D` | 通过桌面快捷方式启动 DeskTodo |

## 命令行

DeskTodo 为单实例程序。下列命令既可用于首次启动，也可发送给正在运行的实例：

```powershell
DeskTodo.Next.exe --show
DeskTodo.Next.exe --new-fence
DeskTodo.Next.exe --new-game-fence
DeskTodo.Next.exe --map-folder
DeskTodo.Next.exe --refresh
DeskTodo.Next.exe --auto-organize
DeskTodo.Next.exe --toggle-visibility
DeskTodo.Next.exe --toggle-lock
DeskTodo.Next.exe --settings
DeskTodo.Next.exe --screenshot
DeskTodo.Next.exe --lan-transfer
DeskTodo.Next.exe --backup-layout
DeskTodo.Next.exe --restore-layout
DeskTodo.Next.exe --toggle-blackhole-bg
DeskTodo.Next.exe --exit
```

## 数据与配置

主要用户数据保存在：

```text
%APPDATA%\DeskTodo.Next\
├─ config.json                 格子布局和项目归组
├─ desktop-icon-layout.dat     普通桌面图标的多显示器相对位置
├─ Fences\                     格子存储目录
├─ todo-widget.dat             Todo 状态
├─ pomodoro-widget.dat         番茄时钟状态
├─ lan-transfer-folder.txt     快传接收目录
├─ translation-preferences.json 翻译引擎与语言偏好（不含截图、原文、译文或凭据）
└─ Screenshots\                图片目录不可用时的截图回退目录
```

`desktop-icon-layout.dat` 保存普通桌面图标的显示器、相对坐标和手动摆放标记。格子成员不参与桌面补位。首次改写布局进行补位或手动排齐前，程序在同一目录保留一份 `desktop-icon-layout.before-compact.dat`。这是内部坐标快照，托盘菜单的布局备份另行保存。

其他位置：

- 截图保存窗口初始建议位置为 `%USERPROFILE%\Pictures\DeskTodo Screenshots`，可自行选择其他文件夹。
- 黑洞设置保存在 `HKEY_CURRENT_USER\Software\DeskTodo\BlackHole`。
- 测试时可通过 `DESKTODO_DATA_ROOT` 环境变量把配置写入隔离目录。

修改或清理配置前请先退出 DeskTodo。重要布局建议先在设置中心导出 `.bak` 备份。

## 测试

完成 Release 构建后可运行：

```powershell
$release = ".\DeskTodo.Next\build\Release"

& "$release\DeskTodoNativeSmoke.exe"
& "$release\DeskTodoLogicalFenceSmoke.exe"
& "$release\DeskTodoAsyncFileMoveSmoke.exe"
& "$release\DeskTodoIconCacheSmoke.exe"
& "$release\DeskTodoOleFileMoveSmoke.exe"
& "$release\DeskTodoFenceRendererSmoke.exe"
& "$release\DeskTodoBlackHoleSmoke.exe"
& "$release\DeskTodoOcrSmoke.exe"
& "$release\DeskTodoTranslationSmoke.exe"
& "$release\DeskTodoTranslationWindowSmoke.exe"
# 可选联网检查，只发送合成测试图片在本机识别出的测试句
& "$release\DeskTodoTranslationLiveSmoke.exe" --live
```

测试范围包括：

- 配置原子写入、布局、吸附和多显示器相对坐标
- 文件名冲突处理、格子逻辑归组、桌面刷新持久化和游戏启动项约束
- Todo 优先级、到期日、排序及旧版状态迁移
- 被占用程序、文件夹和快捷方式的格子拖放
- 第二屏新落点不被旧恢复轮次覆盖、普通目录及 `.lnk` 的落点持久化
- 后台文件移动、图标提取、OLE 批次完成和 D2D 视口裁剪
- 黑洞参数校验和进程控制
- OCR 基础识别
- 截图翻译的本地 OCR 交接、UTF-8 分段、响应解析、错误处理、偏好保存，以及原文修改、OCR 复用、语言交换、取消、复制和关闭窗口；翻译偏好测试默认使用独立临时目录，也可通过 `DESKTODO_DATA_ROOT` 指定测试目录，窗口复制测试需要真实 Windows 桌面剪贴板权限
- 截图工具栏、格子菜单、桌面拖放和悬浮提示的交互探针

当前多显示器修复的 Release 回归结果：

- `DeskTodoNativeSmoke.exe`：140 项检查，0 失败。
- 异步文件移动、图标缓存、OLE 完成协议与 D2D 裁剪：共 70 项检查，0 失败。
- `DeskTodoLogicalFenceSmoke.exe`：通过，包含显示器断开、重连和显示器标识变化恢复检查。
- `git diff --check`：通过。

`DeskTodoDesktopDragProbe.exe` 用于交互式桌面测试，需要在 DeskTodo 正在运行且使用真实 Windows 桌面的会话中执行。

手动运行 `DeskTodoDesktopDragProbe.exe --verify-fence-drop` 会在当前桌面创建五个临时空文件，通过与格子拖出相同的 Shell 方法反复显示和定位其中一个，同时采样另外四个图标。可在参数后追加已收纳文件的完整路径，这些路径只用于检查可见性。程序正常返回时清理本次创建的临时文件。输出中的 `drops=6` 表示六次定位都成功，`exposed=0` 和 `other-exposed=0` 表示采样时没有看到其他被收纳图标。该测试不移动鼠标，也不执行多屏断电测试。

2026-10-27 的 DeskGo 静态分析、后台文件操作、拖动闪烁和热插拔修复见
[实现与验证记录](docs/deskgo-movement-improvements.md)。

2026-10-28 新增截图翻译的有道静态分析依据与范围见
[有道截图翻译分析](docs/youdao-screenshot-translation-analysis.md)。
独立实现、使用方式及真实联网验证见[截图翻译说明](docs/screenshot-translation.md)。

## 项目结构

```text
DeskTodo/
├─ DeskTodo.Next/                 当前主工程
│  ├─ src/App/                    启动、单实例和命令分发
│  ├─ src/Managers/               格子与布局管理
│  ├─ src/Rendering/              Direct2D 格子渲染
│  ├─ src/Services/               文件、Shell、配置、OCR、布局服务
│  ├─ src/Window/                 设置、截图、快传和组件窗口
│  ├─ src/Components/BlackHole/   黑洞控制与 Direct3D 11 渲染
│  └─ tests/                      原生与交互测试
├─ reference_repos/
│  └─ ghostty-blackhole-main-old/ 历史参考子模块（不参与构建）
├─ docs/                          设计、审计和黑洞文档
├─ design-system/                 DeskTodo 视觉设计规范
├─ widgets/                       早期组件脚本与参考资料
└─ artifacts/                     验证记录
```

## 实现说明

- 桌面格子使用全虚拟屏幕透明分层窗口渲染，格子之外保持鼠标穿透。
- 程序采用 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`，布局按显示器稳定标识保存 96-DPI 相对锚点，并在运行时换算为物理像素。
- 桌面项目通过 Windows Shell 桌面视图抑制和逻辑归组状态同步；真实文件路径与属性保持不变。
- 删除、打开、快捷方式和桌面位置等操作尽量使用 Windows Shell 原生接口。
- 黑洞使用项目内的 Direct3D 11 后端，作为 DeskTodo 的独立模式启动；设置保存在用户注册表中。

## 安全提示

- 局域网快传没有公网穿透能力，也不应通过路由器端口转发暴露到互联网。
- 恢复布局会覆盖当前格子布局，执行前请确认备份文件来源可靠。
- 强制结束进程可能来不及释放格子项目状态；正常情况下请从托盘菜单退出。

## 第三方代码

项目包含或参考了第三方开源代码，主要包括：

- `reference_repos/ghostty-blackhole-main-old`
- `third_party_audit/Blackhole`

多显示器页面隔离、热插拔后保留各显示器布局等设计参考了
[FreeFallingSnow/SnowDesktop](https://github.com/FreeFallingSnow/SnowDesktop)。DeskTodo
未直接复制其源代码；由于 SnowDesktop 使用 GPL-3.0，发布或再分发时还应阅读其
[许可证文件](https://raw.githubusercontent.com/FreeFallingSnow/SnowDesktop/main/LICENSE)。

发布或再分发前，请同时检查主仓库与各子模块中的许可文件和声明。

## 多显示器热插拔修复说明

### 问题表现

第二个显示器断电时，Windows Explorer 可能会把该显示器上的桌面图标临时投射到主屏。旧逻辑在这个过渡阶段采集布局，可能把临时坐标保存成真实坐标。显示器重新连接后，原有显示器标识也可能发生变化，导致格子和桌面图标无法匹配回原屏幕。

另外，图标恢复曾在界面线程中使用重复等待，显示拓扑变化后 Direct2D 吸附线画刷还可能继续引用旧的渲染目标，这会造成蓝色吸附线消失、位置修正失效以及拖动卡顿。

### 当前实现

- 对显示器拓扑进行多次采样，只有拓扑稳定后才开始恢复。
- 按显示器稳定 ID、屏幕几何、工作区、DPI 和主副屏属性匹配布局。
- 离线显示器的普通桌面图标单独停放，不与格子逻辑归组混淆，也不会被临时主屏投射覆盖。
- 一次向 Explorer 提交整组图标坐标，随后按定时器分批核验；避免逐项恢复时相互挤占空位，导致启动后下移一行。
- 成功恢复的图标立即退出重试；其他图标仍在恢复时，继续采集用户已调整的新位置。
- 原生桌面拖动期间暂停恢复，放下后读取真实落点并保存；用户的新落点优先于旧恢复任务。
- 拖动期间保持交互拓扑不变，恢复任务在拖动结束后继续执行。
- 显示拓扑变化时释放并重建对应 Direct2D 渲染资源，保证吸附辅助线始终绑定当前渲染目标。
- 番茄时钟和 Todo 组件在拉伸后统一进行布局、字体和控件区域缩放，并在窗口尺寸变化后完整重绘。

这些改动解决了显示器重连后吸附线消失、位置恢复异常和拖动卡顿问题；真实硬件断电/上电场景仍建议在目标设备上进行一次验收。
