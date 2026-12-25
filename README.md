# rom-hamster

[![CI](https://github.com/zhouxingoddog312/rom-hamster-qt/actions/workflows/ci.yml/badge.svg)](https://github.com/zhouxingoddog312/rom-hamster-qt/actions/workflows/ci.yml)
[![Release](https://github.com/zhouxingoddog312/rom-hamster-qt/actions/workflows/release.yml/badge.svg)](https://github.com/zhouxingoddog312/rom-hamster-qt/actions/workflows/release.yml)

Windows 11 / Linux 双端 ROM 库管理器：C11 核心 `libromham` + CLI + Qt 6 Widgets GUI。
规格与决策见 [ARCHITECTURE.md](ARCHITECTURE.md)。

当前状态（2026-12-01）：**M0–M5 已实现并出过两个正式版本**，最新发布为 **v0.1.1**
（另有若干未发版提交，见下）。

已具备的能力：

- **导入**：散文件与 zip/7z/rar 压缩包两阶段导入（预扫描 → 零交互执行），压缩包六级分流
  （PSV 整库 / 纯补丁包 / 街机 ZIP / 二义包 / 单 ROM 包 / 混合包）、碟号识别与多碟 m3u、
  补丁归入 `patcher/`、中断续做；`job_items` 单条事务 + 原子改名 + 失败回滚。
- **库与检索**：SQLite 单文件（schema **v8**，14 表 + FTS5），13 维筛选 + 4 种排序，
  详情页 8 类媒体分页（图片走线程池解码与缩略图缓存，视频交外部播放器）。
- **回收库**：删除游戏/文件进 `<库根>/.trash/` 并快照记录，可从「管理游戏 ▸ 回收库」
  还原（重名自动 `(2)`）、彻底删除或清空；CLI 对应 `trash list/restore/purge/clean`。
- **DAT**：`dat import/list/sources/update` 与 GUI `DAT Sources…`；自建源清单、多镜像下载、
  `.part` + sha1 校验 + 续传/重试；命中后回填来源与标准名（可选改名）。
- **去重**：整文件 sha1 + 去头 `canon_sha1`（NES 16 / SNES 512 字节头）；`dedup` 子命令出簇，
  导入时逐项选择忽略 / 共存 / 覆盖；去重删除可选进回收库。
- **导出**：ES-DE / ES / Pegasus 三份前端规格 + 模板引擎，文件名可选
  `original / dat / display`，golden file 逐字节比对。
- **打包与 i18n**：三个 deb、CLI tarball、GUI AppImage、Windows zip（CLI/GUI）与
  Inno Setup 安装包，`SHA256SUMS` 覆盖全部产物；CLI gettext 与 GUI Qt 翻译均为 zh_CN。

状态口径：

- 最近一次本机结果为 `ctest` Linux 26/26、Windows 24/24（含 `core/trash`、
  导入冲突覆盖/共存用例）。
- v0.1.1 之后未发版的提交：Gitee 自动发布下线改人工同步、详情页文件级操作
  （缺失补入 / 替换 / 重命名 / 删除）。
- **实机验收尚未完成**（安装/升级/卸载、AppImage、真实 ROM 库走查与 §14.1 性能指标），
  逐项清单见 [specs/release-current/checklist.md](specs/release-current/checklist.md)。
  在清单走完之前，请把当前版本当作"功能可用、验收未闭环"。

## 依赖

- 构建：CMake ≥ 3.22、Ninja、C11/C++17 编译器（MSVC 2022 / GCC 11+ / Clang 14+）
- 核心：glib 2.66+、sqlite 3.35+、libarchive 3.4+、libxml2 2.9+、zlib（用 pkg-config 探测）
- GUI：Qt 6.8（Core/Gui/Widgets/Network）；可选 Qt Multimedia + MultimediaWidgets
  （`RH_MULTIMEDIA` 默认 ON，装上即启用详情页内嵌视频播放；找不到时自动关闭，
  视频退回首帧缩略图 + 外部播放器）

## 构建

```sh
cmake --preset linux-cli && cmake --build --preset linux-cli
ctest --preset linux-cli
```

四组预设对应 ARCHITECTURE.md 的构建矩阵：`linux-cli`、`linux-gui`、`windows-cli`、`windows-gui`。
Windows 侧验证过的路径是 MSYS2「MINGW64」shell + `mingw-w64-x86_64-*` 包（GCC/CMake/Ninja/pkgconf/glib2/sqlite3/libarchive/libxml2/zlib/qt6-base），
在该 shell 里直接 `cmake --preset windows-cli` 即可；MSVC 2022 + vcpkg 为备选路径，尚未验证。

> **Windows GUI 的构建目录必须在纯 ASCII 路径下**：Qt 6.12 的 `moc` 无法在含非 ASCII
> 字符的绝对输出路径下创建文件（读取中文源码路径正常）。仓库路径含中文时，请用
> `-B` 把构建目录指到 ASCII 路径：
>
> ```sh
> cmake --preset windows-gui -B C:/rhbuild/windows-gui
> cmake --build C:/rhbuild/windows-gui
> ctest --test-dir C:/rhbuild/windows-gui
> ```
>
> `RH_GUI=ON` 的 Windows 配置会在 CMake 阶段检查构建目录并在含非 ASCII 字符时直接报错，
> 附带同样的命令提示。

> **构建目录里的 `rom-hamster-gui.exe` 不是自包含的**：它依赖 MSYS2 的 Qt/GLib 运行时，
> 双击会提示缺少 `libstdc++-6.dll` 等。需要独立运行时请使用打包产物：
> `powershell -ExecutionPolicy Bypass -File packaging/windows/package-zip.ps1 -Gui`
> 生成的 zip，或 `make-setup.ps1` 生成的 `*-win64-setup.exe`（两者都会用 `objdump`
> 递归收集依赖 DLL）。构建树不复制 DLL，是避免运行库版本漂移和构建目录膨胀。

CI 入口：`ci/build-matrix.sh`（Linux 跑本机两组并补 sanitizer，MSYS2 跑本机两组），四组已在本机跑通。
GitHub Actions 跑同一套矩阵（`.github/workflows/ci.yml`）：Ubuntu 24.04 的 CLI/GUI、
ASan+UBSan、Ubuntu 22.04（glibc 2.35 基线）与 MSYS2 MINGW64 的 CLI/GUI，并校验
gettext 目录（`msgfmt --check`）与 Qt 翻译（`lrelease`）。
打 `v*` 标签时 `.github/workflows/release.yml` 在四个平台打包 deb / tar.gz /
AppImage / zip / setup，汇总 `SHA256SUMS` 后发布到 **GitHub Release**。
发布只上传白名单内的正式产物与 `SHA256SUMS`，调试日志只作为
Actions artifact 保留 3 天，不会进入任何 Release。

发布页：[GitHub Releases](https://github.com/zhouxingoddog312/rom-hamster-qt/releases)。

**Gitee 改为手动同步**（其附件 API 对大文件不稳定，不再走 CI）：

1. 把 GitHub Release 里该版本的全部资产下载到本地一个目录，例如 `dist/v0.1.1/`；
   装了 GitHub CLI 的话也可以 `gh release download v0.1.1 --dir dist/v0.1.1`。
2. 打开 Gitee Releases，编辑同标签的 Release，把目录里的文件逐个上传为附件。
3. 上传后核对：附件数量与 GitHub 一致，且与 `SHA256SUMS` 对得上。

## 仓库与同步

| 角色 | 地址 |
|---|---|
| 主仓（GitHub） | https://github.com/zhouxingoddog312/rom-hamster-qt |
| 镜像（Gitee） | https://gitee.com/goddog312/rom-hamster-qt |

主仓是唯一提交入口，Gitee 只做单向镜像，不单独在镜像上提交。

首次配置（本机已配置过，换机器时执行）：

```sh
git remote add origin https://github.com/zhouxingoddog312/rom-hamster-qt.git
git remote add gitee https://gitee.com/goddog312/rom-hamster-qt.git
```

日常同步（先推 GitHub，再推镜像）：

```sh
git push origin main --tags
git push gitee main --tags
```

拉取只从主仓：`git pull --ff-only origin main`。
不用 `git push --mirror`，避免误删镜像侧分支；Gitee 的「镜像」设置可作为备选的纯单向方案，但需要额外配置第三方 token，默认不启用。
认证由 Git Credential Manager（HTTPS）或 SSH 承担，**任何令牌、密钥都不入库**。

## 目录

```
src/core   libromham（唯一持有 SQL 的 store.c 在此）
src/cli    rom-hamster
src/gui    rom-hamster-gui（Qt Widgets）
resources  Qt 资源与图标素材（安装时映射为 hicolor）
data       平台规则、前端规格、desktop/metainfo/man
tests      g_test 单测与 fixtures
packaging  deb / AppImage / Inno Setup
```

## 许可

本项目以 **MIT** 许可发布，见 [LICENSE](LICENSE)。Copyright (c) 2026 zhouxingoddog312。

### Qt（LGPLv3）

`rom-hamster-gui` 以**动态链接**方式使用 Qt 6（Core/Gui/Widgets/Network，可选 Multimedia），按 LGPLv3 分发：

- 安装包内附 Qt 许可证文本与源码获取地址（发布时写入 `share/doc/rom-hamster/Qt-LICENSE*`）；
- 不静态链接 Qt，也不修改 Qt 源码；
- 用户可自行替换 Qt 动态库：Linux deb 装的 Qt 位于 `/usr/lib/rom-hamster/qt6/`，AppImage 解包后位于 `usr/lib/`，Windows 安装目录下为 `qt6/` 子目录，用同版本兼容的 Qt 库覆盖同名文件即可；
- CLI（`rom-hamster`）与核心库 `libromham` 不链接任何 Qt 模块。
