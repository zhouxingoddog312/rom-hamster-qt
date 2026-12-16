# 当前版本实机验收清单（0.1.1 同号重发）

编写日期：2026-12-01。状态：**全部未勾选**。

本清单取代 `specs/release-v0.1.0/checklist.md`（后者作为历史记录保留），并合并了三处
分散的走查项：

- v0.1.0 的安装/升级/卸载与打包验收；
- `specs/dat-phase5/checklist.md` 里的 GUI DAT 走查（自动化部分已勾选，实机部分在此）；
- `specs/dedup-phase1/checklist.md` 的「实机走查」A/B/C 三节。

自动化部分（双端构建、`ctest`、`msgfmt`/`lrelease`、AppStream 校验、glibc 基线）由 CI
与本机完成，不重复列；本清单只列**必须有真实机器与桌面会话**的项。任何一项失败都阻断发布。

> 发版号说明：本版沿用 `0.1.1`，不升号；走查对象是**当前工作区重新打包的 0.1.1 产物**，
> 不是仓库里已有的 v0.1.1 Release 资产。同号重发不会由"打标签"再次触发 CI，
> 因此第 0 节的产物要么本机用 `packaging/` 脚本出，要么验收通过后再决定覆盖同标签资产。

## 0. 取产物与双端发布

- [ ] 打 `v0.1.1` 标签触发 GitHub Actions，四个打包 job 全绿
- [ ] GitHub Release 只有白名单资产：三个 deb、CLI tarball、GUI AppImage、
      Windows `windows-x64.zip`、`windows-x64-cli.zip`、`win64-setup.exe`、`SHA256SUMS`；
      不得出现 `.log`、`*-debug*.txt`
- [ ] 把全部资产下载到本地 `dist/v0.1.1/`；Linux 上 `sha256sum -c SHA256SUMS` 全通过
      （Windows 用 `certutil -hashfile <文件> SHA256` 逐项对照）
- [ ] Gitee 同标签 Release 由人工上传：附件**数量与文件名**逐项与 GitHub 一致，
      且 `SHA256SUMS` 内容一致
- [ ] 任一端执行 `rom-hamster version`，输出 `0.1.1`

## 1. Linux deb（Ubuntu 22.04、24.04、Debian 12 各一遍）

- [ ] `sudo apt install ./rom-hamster_0.1.1_amd64.deb ./rom-hamster-data_0.1.1_all.deb ./rom-hamster-gui_0.1.1_amd64.deb`
      无未满足依赖（GUI 包自带 Qt，不应拉发行版 Qt 包）
- [ ] 新开终端 `rom-hamster --version`、`rom-hamster help` 正常
- [ ] 应用菜单出现 ROM Hamster，双击启动到主窗口；首启可选库目录并建库
- [ ] 导入一个真实 ROM 目录，列表出现记录；关闭再开，数据仍在
- [ ] 升级：先装**上一版** deb 并建库，再装 0.1.1，数据库自动迁移（v5/v6 路径）且记录不丢
- [ ] `dpkg -P rom-hamster-gui rom-hamster-data rom-hamster` 干净卸载
- [ ] 卸载后用户库目录（自选目录或 `~/.local/share/rom-hamster`）仍在

## 2. Linux AppImage（Ubuntu 22.04 优先）

- [ ] `chmod +x rom-hamster-0.1.1-linux-x86_64.AppImage` 后双击可运行
- [ ] 首次启动单独记录挂载耗时（不套用 deb 阈值）
- [ ] `./rom-hamster-0.1.1-linux-x86_64.AppImage --cli stats` 走 CLI 应急入口
- [ ] 用新版 AppImage 直接覆盖旧文件升级，用户数据保留

## 3. Linux CLI tarball

- [ ] 解压 `rom-hamster-0.1.1-linux-x86_64.tar.gz`，在**未安装** deb 的机器上
      `bin/rom-hamster --version` 可运行（只依赖系统 glib/sqlite/libarchive/libxml2/curl）
- [ ] `LANG=zh_CN.UTF-8 bin/rom-hamster version` 输出中文

## 4. Windows zip（CLI / GUI 两个包）

- [ ] 解压到**没有 MSYS2/Qt** 的 Windows 11，双击 `rom-hamster-gui.exe` 可启动，
      标题栏与任务栏是应用图标，不弹黑色控制台窗口
- [ ] `rom-hamster.exe --version` 在 cmd 里返回 0，无缺 DLL 提示
- [ ] 中文/日文长文件名 ROM 导入后列表显示正常
- [ ] 拖拽目录到窗口触发导入，进度可见、可取消

## 5. Windows Inno Setup 安装包

- [ ] 静默安装：`rom-hamster-0.1.1-win64-setup.exe /VERYSILENT /SUPPRESSMSGBOXES`
- [ ] 开始菜单与桌面快捷方式都能启动 GUI，CLI 在新 cmd 里可用
- [ ] 程序运行中再次安装：自动关闭旧实例后原地覆盖，不产生第二个「应用和功能」条目
- [ ] 卸载后 `%APPDATA%\rom-hamster` 保留；重新安装能读到旧配置与库

## 6. 功能走查 A：导入与平台判定

准备一个测试目录：至少含 1 个散装 ROM、1 个单 ROM zip、1 个 PSP/PSV 整库目录、
1 个纯补丁包（`.ips/.bps`）、1 个二义扩展名包（如 `.bin`）、1 个多碟 CD 目录。

- [x] 空配置首启：选空目录 → 建库 → 主窗口可操作；关闭再启动仍记住该目录
- [x] 菜单与拖拽两条入口都能导入，预扫描与执行各有一段进度，取消后作业线程退出
- [x] 二义扩展名包逐条指定平台；不指定时执行时跳过且不计入可导入数
- [x] 街机 ZIP（多文件）与混合包按整包/逐条分流到正确目录
- [x] 纯补丁包归入已有游戏的 `patcher/`；未归属项跳过
- [x] 多碟目录生成按碟号排序的 m3u，碟号正确
- [x] 中文/日文长文件名在列表与详情页均正常显示
- [x] 单文件 / 单 ROM 压缩包导入：生成的游戏目录名**不带** `.zip` / `.gb` 等后缀
- [x] 确认导入框：单行按钮左侧为「继续」「取消」，右侧为「显示详情」；点开详情只向下扩展、
      **宽度不变、高度随内容（上限约 360px，超出用滚动条）**，按钮不动，收起后尺寸复原；
      全部文案为中文，无 Yes / No / Show Details 等英文残留
- [x] 查重对话框「全部设为」与「处置」两处下拉的选项名一致（忽略 / 共存 / 覆盖）
- [x] 菜单与按钮标签不带省略号（导入目录 / 导入文件 / 删除游戏等）
- [x] 重复导入同一目录：最多两个对话框——发现重复文件 → 确认导入；冲突处理方式
      （覆盖 / 改名共存 / 跳过）在确认框内选择，正文只按 `平台/游戏目录/文件名` 列出；
      已由查重处置的文件不再作为冲突二次询问；覆盖的旧文件进回收库
- [x] 覆盖 / 共存两种策略下结果均为「成功 1、跳过 0」，且不出现「正常」按钮

## 7. 功能走查 B：详情页文件操作（v0.1.1 之后新增）

- [ ] 详情页 ROM 分页列出缺失文件时，点击状态列可补入指定文件，记录摘要更新
- [ ] `Import / Replace` 替换已有文件：确认后旧文件进入**回收库**，
      新文件落位；摘要变化时弹出提示
- [ ] `Rename`：后缀不变可改名；改成已存在名字或改后缀被拒绝且保留原名
- [ ] 删除区有两个并排按钮：
      - 「文件移入回收库」（A）：文件进回收库，**记录保留**，行仍在且状态变「缺失」；
        可从回收库还原本文件，或点「补入 / 替换」装入新文件。仅当文件在磁盘上时可用。
      - 「删除该条记录（及文件）」（B）：文件进回收库并删除该记录，**行消失**；
        对状态为「缺失」的条目同样可用（只删记录）；同目录其他文件不受影响。
- [ ] 回收库：列表显示名称/平台/类型/原位置/删除时间；还原后文件与记录都回来
      （目标重名自动 `(2)`）；A 类条目还原后文件回原位、记录本就保留，状态恢复正常；
      彻底删除与清空后文件从磁盘消失
- [ ] 媒体分页（封面/截图/视频/横幅/合成图/补丁）重复上述四项同样成立
- [ ] 说明分页的 intro 文件双击可用系统程序打开

## 8. 功能走查 C：重复识别（方案 B）

准备：同一 ROM 的两份拷贝（`game.nes` 与 `game - 副本.nes`），再加一份带 16 字节
NES 头的同内容 ROM；三者应判为同一簇。

- [ ] 导入时弹出重复处置对话框：列出源文件/已有文件/大小/相似度/处置方式
- [ ] 处置下拉为 Ignore / Keep both / Overwrite，「Set all to」+「Apply to all」生效；取消不产生改动
- [ ] 选 Keep both：目录出现 `game (2).nes`，两份都在，列表两条记录
- [ ] 选 Ignore：该组不复制、不新增记录，其他文件照常导入
- [ ] 选 Overwrite：目标被替换，记录数不增加，详情页摘要已更新
- [ ] 「删除所选文件」确认框与底栏按钮为中文；确认后旧文件进**回收库**，
      勾选「直接永久删除」时文件从磁盘消失且不进回收库
- [ ] `Find Duplicates` 列出重复簇；勾选「Compute missing hashes」后 Scan，
      缺失计数减少，关闭对话框后主窗口可正常操作
- [ ] `rom-hamster dedup --root <准备目录>` 列出 1 个簇含三份（含带头那份），退出码 **1**
- [ ] 无重复目录退出码 **0**；参数/库/IO 错误退出码 **2**

## 9. 功能走查 D：DAT

- [ ] 菜单 `DAT Sources` 列出清单全部平台，本地已下载显示大小，未下载状态清晰
- [ ] 「检查更新」正常结束；断网时给出可读错误，不崩溃、不卡界面
- [ ] 「更新」下载时进度条推进，取消后线程退出（窗口可正常关闭）
- [ ] 拔网线/挂起后重试，能续传并最终通过 sha1 校验
- [ ] 更新完成后选择导入索引，`stats` 中 DAT 匹配数增加
- [ ] `rom-hamster dat update --check --quiet` 无输出；已最新 0、有更新 1、出错 2
- [ ] 多碟/标准名：导入唯一命中 DAT 时可选标准文件名，改名失败保留原名

## 10. 功能走查 E：设置菜单与配置覆盖

- [ ] `Settings → Program Settings` 改库根目录，提示"重启后生效"；重启进入新库
- [ ] 平台规则编辑器：保存后 `~/.config/rom-hamster/platforms.conf`（Windows
      `%APPDATA%\rom-hamster\platforms.conf`）出现，重启后生效
- [ ] 故意写入非法语法并保存：保存前报错且不落盘
- [ ] DAT 源清单编辑器、前端规格编辑器同样可保存并在下次导入/导出时生效
- [ ] `Open Config Directory` 能打开配置目录

## 11. 命令面回归（Linux 与 Windows 各一遍）

- [ ] `list`（含 `search` 别名）、`show`、`edit`、`delete`、`stats`、`export`、`trash` 均可用
- [ ] `delete --with-files` 后条目出现在 `trash list`；`trash restore` 还原文件与记录，
      `trash purge` / `trash clean` 才真正删除磁盘文件
- [ ] `export` 三份前端规格产物可被 ES-DE / ES / Pegasus 正常读取
- [ ] `dat import/list/sources` 可用
- [ ] `dedup`、`dat` 的中文文案在 `LANG=zh_CN.UTF-8` 下正常，无 `?` 乱码
- [ ] 未知子命令返回 2 并打印用法

## 12. §14.1 性能记录（10000 条测试库，参考机型）

| 指标 | 阈值 | Linux 实测 | Windows 实测 |
|---|---|---|---|
| 冷启动到主窗口可见 | Linux < 1.5 s / Windows < 2.0 s | | |
| AppImage 首次启动（含挂载） | 单独记录 | | |
| 首屏列表渲染 | < 300 ms | | |
| 连续滚动 10 s 帧间隔 | p95 ≤ 33 ms，最大 ≤ 100 ms | | |
| 关键字筛选响应 | < 200 ms | | |
| 打开详情页（元数据 / 首图） | < 150 ms / < 400 ms | | |
| 滚动 10 s 后 RSS 增量 | < 50 MB | | |
| 导入进度刷新 / 取消退出 | ≤ 200 ms / < 1 s | | |

与上次基线比较，劣化超过 20% 即阻断发布。

## 13. 结果记录

- 验收人：
- 日期：
- 未通过项与复现步骤：
- 结论（通过 / 阻断）：
- 遗留到下一版的项：
