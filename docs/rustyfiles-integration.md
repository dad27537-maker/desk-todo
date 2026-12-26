# DeskTodo 内置文件工具

右击托盘 **文件管理** 或右击格子 **在文件管理中打开**。文件浏览、确认、预览、搜索、网络连接和工具均使用现有 WinUI 文件管理窗口。无需另开 RustyFiles 工作区。

## 功能与操作范围

| 入口 | 使用方法与边界 |
| --- | --- |
| 标签与会话 | 标签可拖动排序、固定和改名。以新名称保存全部标签、两栏地址和选中标签。打开会话会追加标签。密码不随会话保存。 |
| 更多 → 视图与预览 | 切换详情、紧凑、图标与照片、内嵌预览。在列表中按住 Shift 点击其他列头可依次追加排序条件，重复 Shift 点击切换该列方向。按类型分组时可直接选中当前列表中的一组文件。缩略图只为显示中的本地图片请求，同时最多两项。空格保留原弹出预览。 |
| 更多 → 文件工具 | 批量改名支持名称替换、`{name}`、`{n}` 与保留扩展名。按规则整理会把匹配文件移到另一栏，匹配文件名、大小和修改时间。两者都先预览再应用，已有同名目标时停止。规则仅手动执行。 |
| Ctrl+Z / Ctrl+Y | 撤销、重做本窗口内记录的重命名与规则整理。执行前检查源项目的大小和时间，失败时尝试回滚。普通复制、移动、删除和包内修改不在这份历史中。 |
| 更多 → 收藏、标签与暂存 | 收藏目录、为选中的文件或目录设置标签、按记录定位。暂存只保留路径，可跨标签复制，关窗清空。 |
| Shift+F2 | 比较两边当前目录的直接子项。可选择对大小相同、修改时间相差不超过 2 秒的文件做逐字节比较。差异可选回当前栏。不会自动同步。 |
| 空间占用与重复文件 | 统计选中的单目录或当前目录，显示最大的 30 项，当前层散文件合并统计。点击树图中的区块可定位列表项，选中目录可打开。文件夹逻辑大小会回填到当前列表，可点击大小列排序，刷新或离开后清除。按大小筛选后顺序读取文件做 SHA-256 查重。最多检查 10 万个非空文件，显示 500 对。跳过系统、离线、重解析点和不可访问内容。结果仅用于定位，不自动删除。 |
| 双栏复制 | 普通本地文件调用 fastcopy / CopyFile2，可暂停、继续、限速、快速检查或逐字节校验。已知同名冲突、网络路径、特殊介质、顶层重解析点等仍走原有流程。取消和失败后保留已经完成的文件。移动、删除和格子拖放仍由原服务处理。 |
| 更多 → 创建压缩包 | 创建 ZIP、7z、TAR、TAR.GZ 和 TAR.ZST，支持分卷。ZIP 与 7z 可加密。密码通过进程标准输入传递。 |
| 包内菜单 | 浏览 ZIP、7z、RAR、TAR 系列和 ISO 等。在可编辑包中使用新建文件夹、重命名、删除、从另一栏添加。修改由引擎重写临时包后提交。RAR 和分卷包不提供编辑。分卷 RAR 从首卷进入，保持所有卷在一起。包内删除不能撤销。 |
| 解压到另一栏 | 写入新建目录，保留成员相对路径。包内无选择时解压整个包。已有目标会拒绝写入。取消或解压失败后可能保留已完成内容。 |
| 转换格式 | 选中文件后按类型输出图片、文本、文档、表格、音视频或压缩包。目标格式是否可用由输入和系统编码器决定。转换写在原目录，取消在文件或合并任务间生效。 |
| F3 / 全盘 | 逐盘建立文件名索引，优先使用 NTFS USN 增量更新。无日志时可复用 15 分钟内的快照。可手动重建。每个本地固定磁盘最多显示 200 条。默认排除隐藏项目、系统目录、AppData、回收站、node_modules、.git 和部分开发缓存。不扫描网络盘和可移动盘。 |
| 网络与传输 | HTTPS 下载队列支持每行一个地址，每批最多 100 项，按顺序保存到当前目录，可暂停、继续或取消。连接异常最多自动重试两次，只有服务器支持且能核对同一资源的强 ETag 和区间时才续传。不跨重启保存队列。FTP/SFTP 可浏览目录、单文件下载与确认上传。首次连接 SFTP 要核对服务器主机指纹，点击信任后保存到当前用户的 OpenSSH known_hosts。FTP 为明文协议。下载先写临时文件，使用支持备用数据流的本地目录。FTP/SFTP 下载目标还需要支持硬链接。 |
| Ferry 附近传输 | 打开对话框后运行服务，默认仅配对设备可见。可临时向所有附近设备显示、核对配对码、测速、发送所选文件及接收或拒绝传输。关闭对话框停止服务。原 DeskTodo 局域网快传不受影响。 |

## 桌面与插件

所有入口均位于文件管理栏的 **更多** 菜单。新安装默认关闭系统级选项。通过 **桌面与插件 → 桌面与 Shell** 分别设置以下功能。

- **文件夹与驱动器** 在当前用户的 Directory、Drive 下注册默认打开命令，二次确认后才生效。系统打开目录时，DeskTodo.Next.exe 通过当前用户的管道转交现有 WinUI 窗口。关闭开关或正常退出时还原先前默认值。如果用户在此期间切换了其他程序，会保留后来的选择。异常退出后路由命令会尝试回退到 Explorer。移走或删除程序文件前，请在原安装位置关闭接管并正常退出。
- **Win+E** 单独启用，关闭后解除。启用后程序运行期间按 Win+E 调出内置文件管理。此选项只影响快捷键。
- **全局 DirectLook** 调用官方预览组件，在资源管理器或桌面选择文件后用空格快速查看，兼容 QuickLook 的优先级。启用期间会有后台预览进程，正常退出会通知本实例关闭。配置与实例名独立。文件管理内也可选择一到两个本地文件，在 **视图与预览 → DirectLook 预览或对比** 使用。未开启全局选项时，单文件空格仍使用原 WinUI 预览。
- **Dock** 在各显示器工作区底部显示浮动工具条，可仅显示于主屏。开始菜单包含常用目录和安装的插件，搜索使用 DeskTodo 原搜索，收藏使用文件管理收藏，窗口菜单可切换应用，控制菜单打开系统设置或关闭 Dock。显示拓扑改变时按新工作区重新布局，保留系统任务栏与桌面格子。
- **任务栏模式** 沿屏幕下边缘显示运行窗口、时钟和 Dock 的全部命令。可选择仅主屏。与 Dock 同时勾选时，任务栏优先。与 Explorer 共存时使用 [Windows AppBar](https://learn.microsoft.com/en-us/windows/win32/shell/application-desktop-toolbars) 协商工作区，不终止 Explorer。要腾出原任务栏的位置，可手动在 **控制 → Windows 任务栏** 开启自动隐藏，关闭 DeskTodo 后仍遵循 Windows 设置。独立登录会话中没有 Explorer 提供的托盘、通知区与 AppBar 服务，任务栏靠下显示，最大化窗口可能与其重叠。
- **家庭版兼容预设** 在“桌面与 Shell”中勾选任务栏、浮动模式和文件选择。浮动模式按各显示器的可用区域定位，不注册 AppBar，不改变最大化窗口可用的空间。需要预留底边时可取消浮动。按应用后生效，不改变登录 Shell，不要求开机启动。取消这些选项即可退回原界面。无法接收位置通知或 Explorer 拒绝预留底边时，任务栏会在各屏幕可用区域内悬浮。可重新启用任务栏重试。能接收位置通知时，Explorer 重启后还会自动重试注册。
- **系统托盘** 可以从文件管理、Dock 或任务栏进入，按需通过 Windows UI Automation 枚举 Explorer 公开的托盘按钮。每页最多显示 6 项，可以按名称搜索全部已获取的图标，刷新时保留搜索词，清空搜索框恢复全部图标。关闭面板后停止未完成的托盘列表读取。左键请求打开，右键或选择图标旁的“菜单”请求上下文菜单。图标内容变化后请刷新。隐藏区域可能需要手动展开；第三方未提供辅助功能操作时请使用 Windows 原托盘。没有 Explorer 的登录会话仍可使用 DeskTodo 自身菜单。
- **通知中心** 保存最近 40 条本次运行的文件任务和应用消息，可仅看未读、标已读、删除或清空。有已读记录时选择 **清除已读** 即可保留未读消息。可跨页搜索当前来源的标题和正文，搜索不会请求额外通知权限。本地和系统通知每页最多渲染 6 条，切回本地或关闭面板后释放系统通知快照。点击“读取系统通知”才会使用 [Windows 通知侦听器](https://learn.microsoft.com/en-us/windows/apps/develop/notifications/app-notifications/notification-listener) 检查授权。系统允许时展示最近 60 条通知，从系统移除会影响 Windows 中对应的通知。未授权或系统不提供时仍可查看本地消息。系统通知内容不写入历史，关闭面板后释放。
- **第三方应用打开与保存** 通过进程外 [Windows 窗口事件](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwineventhook) 识别兼容的[标准文件对话框](https://learn.microsoft.com/en-us/windows/win32/dlgbox/open-and-save-as-dialog-boxes)。切回现有文件管理窗口后，双击文件或选择一栏并输入文件名。请先核对提示中的应用名。选择文件、同目录的多个文件或左栏和右栏目录后，在原应用确认，保存类型、扩展名和覆盖提示仍由原应用处理。已输入新文件名时，双击文件也沿用这个名字。在文件名框按 Enter 会采用左栏路径，按 Ctrl+Enter 使用已开启的右栏，按 Esc 取消。会话结束后移除输入框及其撤销记录。已有待回填目标或正在执行文件任务时，后续对话框仍由原应用处理。系统未提供对话框事件时，程序会在前台窗口切换时重新识别。点击 **返回原应用** 取消。选择 **本次忽略此应用** 后，同名应用在本次运行中使用原对话框。在 **桌面与 Shell** 勾选恢复忽略并应用，或关闭对话框接管，即可重置。多选和目录选择要求原对话框支持对应操作，部分自绘、网页、受保护或提权窗口无法接入。程序不读取原文件名，不模拟确认，不向其他进程注入代码。

### 解散后从文件夹重建格子

1. 要保留文件夹和内容，请在解散时选择仅移除格子。将文件移回桌面、删除目录或清空目录后，重建只显示文件夹当前的内容。
2. 在文件管理选中原文件夹，或进入该目录并取消选择，打开 **更多 → 桌面与插件 → 从文件夹重建格子**。格子内也可以右键文件夹选择同一命令。
3. 普通文件夹按原路径重新映射，默认收纳目录中的文件夹要通过归属检查。重建会创建新的格子标识，避免重复映射，不移动文件。最近 64 条布局记录保存在用户配置的 `RustyFiles/removed-layouts.json`，包括路径、名称、显示器、位置、尺寸及排序，不保存文件列表。之前版本未记录布局的文件夹使用默认布局。显示器已断开时沿用多屏恢复规则。

### 登录 Shell 的部署和恢复

1. 在 **更多 → 桌面与插件 → Windows 登录 Shell** 查看系统版本，指定目标帐户与目标计算机上受保护的固定程序路径。在当前目录导出一对同后缀 XML。导出本身不会改变本机登录方式。可以用 `DeskTodo.Next.exe --shell-check` 检查主程序旁的 Widgets 运行文件，退出码 0 表示文件齐备。
2. [微软 Shell Launcher](https://learn.microsoft.com/en-us/windows/configuration/shell-launcher/) 支持企业版、教育版及 IoT 企业版等指定版本。家庭版和专业版请保留 Explorer。由管理员先备份策略，在独立测试帐户和有恢复通道的设备上评估。先核对[配置文件](https://learn.microsoft.com/en-us/windows/configuration/shell-launcher/configuration-file)中的帐户、受保护路径与已有策略。导出的是完整配置，已有其他帐户规则时需合并。使用组织的 AssignedAccess/ShellLauncher 管理方式部署，保留可使用 Explorer 的管理员帐户。
3. 在无 Explorer 的登录会话中，`--desktop-shell` 启动同一原生宿主与 WinUI 文件管理，强制显示任务栏。**控制 → 退出并返回 Explorer** 只对本次会话生效。持久恢复时由管理员恢复原策略，或按需合并同后缀的 Explorer 配置，重新登录验证后才能移除程序。

**桌面与插件 → 插件商店** 读取随版本分发的上游目录，展示 8 个 x64 插件。选择安装后核对来源、版本、下载地址和 SHA-256。下载到用户配置目录下的 Addons 分版本保存，校验通过后才解包并提交。安装不会自动启动，手动启动的插件作为独立程序运行。卸载前请关闭插件并备份需要保留的数据。插件商店不会在空闲时联网检查更新。

**桌面与插件 → 文件管理主题** 可按名称或作者筛选 1,967 个主题，应用清单中的明暗偏好、背景和强调色，选择跟随系统可恢复默认。该映射限于文件管理窗口。

## 高级视图

- 在 **视图与预览** 切换详细信息、图标、纵向排列列表、下级目录分栏及照片墙。分栏选择文件夹后读取下一级，切换选择取消旧请求。照片墙可用 Ctrl+Shift+6，显示目录和受支持的图片，缩略图按需加载。
- **Git 状态列** 只对可信的本地固定盘目录开启，需要已安装 Git for Windows。在目录中显示未跟踪、修改、暂存、冲突等状态，子目录汇总显示，可点击列头排序。F5 重新读取，离开目录或切换其他视图后停止。无常驻 Git 进程或监视器。

## 资源与构建

- 个人配置目录为 `%LOCALAPPDATA%\DeskTodo.Next\Widgets\DeskTodo.Next\RustyFiles`。其中 `browser.json` 包含收藏、标签、规则和保存的目录，`Index` 按盘存储文件名索引，`Ferry` 保存设备身份与配对记录。请按个人数据管理。
- 文件引擎按任务运行，网络引擎仅在传输对话框打开期间运行。索引构建最多 3 个低优先级线程，机械盘单线程，单盘查询和原生复制最多 4 个工作线程。ZIP 小文件压缩最多 7 个工作线程，按工作线程复用 Deflate 编码器并在每个成员边界重置，队列预算随下一个文件大小在 4 至 16 MiB 间调整，超过 8 MiB 的成员改为流式压缩，流式 Deflate 最多 6 个线程。这些预算不等于进程内存上限。普通 ZIP 在 1 至 4 级对部分高熵成员进行抽样，预计压缩收益很低时原样存储，仍计算 CRC。抽样可能漏掉局部可压缩数据，可选择 5 或 6 级绕过判断。7z、Zstandard 和并行解压的主要路径最多 3 个工作线程。7z 按约 192 MiB 的预算计算并发数，实际内存还取决于字典和输入。列表使用虚拟化，预览跟随选择防抖并取消过期请求。
- [上游源码](https://github.com/gelenmedya/rustyfiles) 和 [Windows 便携包](https://github.com/gelenmedya/rustyfiles/releases/tag/v1.3.3) 固定为 v1.3.3，下载后校验 SHA-256。[Build.ps1](../DeskTodo.Next/RustyFiles/Build.ps1) 在构建缓存内提取指定模块，以两个锁文件构建 `desk-files.exe` 与 `desk-network.exe`。转换与预览复用官方主二进制的 `convert` 和 `--directlook` 子命令，发行名为 `convert.exe`，由界面调用。请使用 DeskTodo.Next.exe 启动程序。未分发上游独立启动器、安装程序、更新程序或 Shell 扩展。保留 [MIT 许可证](../DeskTodo.Next/RustyFiles/LICENSE.rustyfiles)。
- 本版不直接改写 Winlogon。托盘通过 Explorer 提供的辅助功能接口工作，插件和主题清单跟随打包版本，未移植浏览器扩展安装、上游所有视图细节或全部快捷键。内置下载队列不接管浏览器，也不跨重启恢复。

## 复测

在仓库根目录使用 PowerShell 7。首次构建需要联网和项目规定的 Windows SDK、Visual Studio C++、.NET 10、Rust MSVC 工具链。已有全部依赖时可用 `-SkipRestore`。使用全新输出目录避免混入旧发行包中的独立程序。发布脚本和界面测试脚本在签名前使用 MSVC 的 `editbin.exe`，为 x64 WinUI 主线程预留 8 MiB 虚拟地址，保留原有初始栈提交量。这样可以给大量文件操作后退出时的原生调用留出更多栈空间。

```powershell
./build-managed.ps1
./DeskTodo.Next/tests/RustyFiles.ps1
./DeskTodo.Next/tests/RustyNetwork.ps1
./build.ps1 -NativeOnly -Targets DeskTodoLogicalFenceSmoke
$release = 'D:\DeskTodo-Tests\build\Release'
./DeskTodo.Next/tests/FusionProbe/Run.ps1 -ReleaseDir $release
./DeskTodo.Next/tests/FusionProbe/Run.ps1 -ReleaseDir $release -FileBrowser
# 两台显示器均连接时
./DeskTodo.Next/tests/FusionProbe/Run.ps1 -ReleaseDir $release -DualScreen
```

文件管理空闲采样可用 `./DeskTodo.Next/tests/FusionProbe/Run.ps1 -MeasureIdle`。测试会打开双栏，进入子目录再返回，等待 9.5 秒，默认输出 10 个约 3 秒的区间。设置环境变量 `DESKTODO_IDLE_SAMPLES` 可取样 1 到 28,800 个区间。设置为 1800 可连续测量约 90 分钟。每 100 个区间另记一次本进程各类句柄总数。各列依次是序号、时长（毫秒）、进程 CPU 时间（毫秒）、私有内存（MiB）、托管分配字节、Gen 0 回收次数、工作集（MiB）、进程句柄数和托管堆用量（MiB）。裁剪后重新访问页面会让工作集上升，应结合私有内存、持续时间和句柄变化判断。

下面的命令会把新一轮空闲测试记入独立日志，并统计 CPU 时间、私有内存中位数和最后十次采样的私有内存与句柄变化。测试脚本会检查缺行和样本数，兼容旧日志。OneCorePercent 是占单个逻辑核的百分比。比较版本时，请使用同一台电脑和相同样本数，依次执行测试。

格子仅在启用按类型自动堆叠时请求 Shell 类型。切换到这种分组后会补齐现有文件的元数据。文件移出时同时移除缓存项与淘汰列表节点，避免旧请求把已移除的路径写回。

启用可见空闲清理时，宿主在清理延迟后复用传输计时器，每 5 分钟复查一次内存。相对回收后的基线，专用内存增加至少 8 MiB 或托管堆增加至少 4 MiB，且连续两次满足增长条件时，才尝试在后台回收。拖放、文件任务和文件选择等交互期间暂停回收，沿用冷却限制。切换清理设置后会重新计算观察时间。关闭空闲清理会停用持续观察，文件操作完成后的单次检查保留。

在 PowerShell 7 中运行以下命令可以复测长时间文件移入与压缩。每轮移入测试用同一个宿主依次处理 120 个 128 KiB 文件，每次模拟 120 个拖动回调，再对移入文件逐字节比对。每轮完成后记录 120 秒恢复过程。压缩测试使用 64 个 1 MiB 的合成文件，每批使用独立工作进程，核对全部解压数据。默认工作目录为 `D:\DeskTodo-Tests`，每次测试创建独立子目录。D 盘不可用时中止。编译脚本也在 D 盘创建临时目录。PowerShell 的 `-TestRoot` 和 Python 的 `DESKTODO_TEST_ROOT` 仅接受 D 盘上未重定向的绝对路径。默认在脚本正常返回或抛出异常时清理本次临时目录，保留发布文件和单独指定的测试报告。压缩测试默认在逐项校验成功后立即删除该批临时 ZIP，传入 `-KeepArchives` 可保留。复测使用明确的 Shift 拖动手势，使外部来源默认复制的保护策略保持生效。

```powershell
$logRoot = [IO.Directory]::CreateDirectory("D:\DeskTodo-Tests").FullName
$transferLog = Join-Path $logRoot ("transfer-" + [guid]::NewGuid().ToString('N') + ".log")
$zipLog = Join-Path $logRoot ("archive-" + [guid]::NewGuid().ToString('N') + ".csv")
$release = 'D:\DeskTodo-Tests\build\Release'
$env:DESKTODO_STRESS_ROUNDS = '12'
$env:DESKTODO_RECOVERY_MINUTES = '22'
$env:DESKTODO_STRESS_REFS = '1'
try {
    ./DeskTodo.Next/tests/FusionProbe/Run.ps1 -ReleaseDir $release -TransferStress *> $transferLog
} finally {
    Remove-Item Env:DESKTODO_STRESS_ROUNDS, Env:DESKTODO_RECOVERY_MINUTES, Env:DESKTODO_STRESS_REFS
}
./DeskTodo.Next/tests/FusionProbe/MeasureTransferLog.ps1 -Path $transferLog
./DeskTodo.Next/tests/FusionProbe/MeasureTransferRetention.ps1 -Path $transferLog
./DeskTodo.Next/tests/ArchiveEndurance.ps1 -Release $release -Seconds 780 | Export-Csv $zipLog
```

上例使用 D 盘发布目录，复测其他版本时请调整 `$release`。每轮结束后等待两分钟，最后一轮再追加 22 分钟，每 30 秒记录一次。弱引用诊断会统计存活的提示窗口、文件对象与界面容器，以及提示计时器、回调和各类句柄。诊断进程仅在全部观察结束后主动执行一次托管堆测量。设 `DESKTODO_STRESS_REUSE_PATH=1` 可重复使用同一个文件名，文件内容仍会逐次变化。完成对照后删除此变量。若测试进程退出失败，即使已输出通过标记，该次测试也不合格。

定位移入过程中资源增长时，可在上述轮次和引用跟踪配置下另设 `DESKTODO_FAST_DIAGNOSTIC=1`，并将 `DESKTODO_ISOLATE_IMPORT` 依次设为 `full`（完整界面）、`no-receipt`（关闭结果提示）、`no-grid`（隐藏格子内容）或 `no-transitions`（关闭列表过渡动画）。这几组会缩短间隔，在每轮后主动回收，只用于定位问题。每次用独立测试目录，结束后清除这两个变量。正式压力测试不设置它们，统计脚本会拒绝混用诊断日志。

对照时可在启动前设置 `DESKTODO_MEMORY_MAP=1`，按轮统计本进程的私有提交区、映射区和新加载模块。使用 `DESKTODO_DIAGNOSTIC_LEAVE=1` 可只拖入后取消，核对原文件内容、目标路径和导入状态。该模式的日志单独保存，不计入正式移入统计。测试后移除相应环境变量。分卷 RAR 测试优先读取本地已校验的源码压缩包，本地缺失时会下载到本次 D 盘测试目录并校验 SHA-256。

常规空闲采样脚本不会要求运行时额外回收。单独分析托管堆时，可临时设置环境变量 `DESKTODO_IDLE_LIVE_HEAP=1`。测试进程会在预热后与最后一个样本后分别测量回收前后的托管堆字节数，输出为 `managed start`、`managed end`。诊断回收会改变运行时状态，请单独记录结果并在诊断后移除该变量。

```powershell
$logRoot = [IO.Directory]::CreateDirectory("D:\DeskTodo-Tests").FullName
$log = Join-Path $logRoot ("idle-" + [guid]::NewGuid().ToString('N') + ".log")
./DeskTodo.Next/tests/FusionProbe/Run.ps1 -ReleaseDir $release -MeasureIdle *> $log
./DeskTodo.Next/tests/FusionProbe/MeasureIdleLog.ps1 -Path $log
```

可选的 `DeskTodo.Next/tests/remote_probe.py` 需要独立测试环境中的 asyncssh 和 pyftpdlib，使用回环地址、临时凭据和隔离 SSH 配置。Ferry 回环测试禁用 mDNS。性能对照脚本 `DeskTodo.Next/tests/RustyPerformance.ps1` 需同时保留旧版 build-files 和新版 build-endurance。如有 build-stable，脚本还会与该版本对比。将经过上游清单校验的 HyperDownload 压缩包放在 DeskTodo.Next/build-rf/official-hyperdownload.zip 可复测安装与卸载。多屏断开重连以模拟拓扑验证，双屏选项另测两台真实显示器上的窗口层级。
