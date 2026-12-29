# rom-hamster-qt 竞品功能对标与开发路线图

> **文档用途**：供 rom-hamster-qt 的 AI 开发助手直接纳入开发计划使用。
> **编写日期**：2026-12-20
> **对标对象**：ClrMamePro / Clrmame、RomVault、Igir、oxyromon、SabreTools（纯 ROM 整理校验赛道五款主流工具）
> **现有架构基线**（实现方式均以该基线为落点）：
> - C11 核心库 + Qt Widgets GUI，core / cli / gui 三层分离，MIT 开源
> - SQLite 作为库数据库；已有 DAT 导入、canon_sha1（去 ROM 头哈希）去重、回收库（recycle bin）、多碟 m3u 生成、补丁（patcher）归档、ES-DE 格式导出、表格筛选排序与列宽记忆
> - 目标平台：Windows / Linux 原生
>
> **每项功能统一给出**：功能说明 → 详细实现方式（模块划分 / 数据表变更 / 核心算法 / 依赖库）→ 国内网络适配方式 → 优先级与工作量预估。

---

## 目录

- [一、DAT 生态与源管理](#一dat-生态与源管理)
- [二、ROM 集修复与整理工作流](#二rom-集修复与整理工作流)
- [三、格式转换与压缩处理](#三格式转换与压缩处理)
- [四、补丁与增强资源管理](#四补丁与增强资源管理)
- [五、校验与元数据增强](#五校验与元数据增强)
- [六、批量自动化与体验增强](#六批量自动化与体验增强)
- [七、国内生态专属适配](#七国内生态专属适配)
- [八、落地优先级路线总表](#八落地优先级路线总表)
- [九、给开发 AI 的整体实现约束](#九给开发-ai-的整体实现约束)

---

## 一、DAT 生态与源管理

### 1.1 内置官方 DAT 源订阅与一键更新

**对标**：Igir（内置 dat-o-matic 源）、RomVault（DAT 树）
**优先级：高　｜　预估工作量：中（3–5 天）**

**功能说明**
用户无需手动寻找下载 DAT 文件。软件内置 No-Intro、Redump、MAME（listxml）、FBNeo、TOSEC、No-Intro 1G1R 等主流官方 DAT 源清单，GUI 中按"厂商 → 系统"树状展示，勾选后一键下载、解析、入库；已订阅源支持检查更新（比对远端版本号/发布日期），仅增量更新变化的 DAT。

**详细实现方式**

1. **新增模块** `src/core/datsource/`：
   - `datsource_registry.c/h`：内置源清单。以 JSON 资源文件（`resources/dat_sources.json`）形式随程序分发，字段示例：
     ```json
     {
       "id": "no-intro",
       "name": "No-Intro",
       "homepage": "https://datomatic.no-intro.org",
       "dat_url_templates": ["...主地址", "...镜像地址1", "...镜像地址2"],
       "auth_required": false,
       "category": "cartridge",
       "update_check": "version_tag"
     }
     ```
   - `datsource_fetch.c/h`：下载器，复用/新写一个基于 Qt Network（GUI 层）或 libcurl（core 层，若 core 要无 Qt 依赖则用 libcurl 并把进度通过回调上报）的 HTTP 客户端，要求支持：自定义 UA、超时、断点续传、多镜像自动 failover、HTTP/SOCKS5 代理。
   - `datsource_sync.c/h`：版本比对。每个源记录 `last_version`（远端返回的 DAT 版本号或文件 ETag/Last-Modified），本地 SQLite 存 `dat_source_state` 表，更新时先 HEAD 请求比对，不一致才下载。
2. **数据表变更**：
   ```sql
   CREATE TABLE dat_source_state (
     source_id TEXT PRIMARY KEY,
     enabled INTEGER NOT NULL DEFAULT 0,
     last_version TEXT,
     last_check_at INTEGER,
     last_error TEXT
   );
   ```
3. **GUI**：新增"DAT 源管理"对话框（QTreeView + 勾选模型），更新进度接入统一任务面板（见 6.2）。
4. **核心算法**：多镜像 failover = 按优先级顺序尝试地址，单次失败指数退避（1s/2s/4s），全部失败记录 `last_error` 并在 GUI 提示切换镜像或配置代理。

**国内网络适配方式**
- No-Intro（datomatic）国内可直连但不稳定；Redump（redump.org）国内可直连；MAME listxml 可从 Progetto-SNAPS / MAME 官方获取，GitHub 发布的 DAT 包需镜像。
- 每个源的 `dat_url_templates` 数组中预置 GitHub 反代镜像（如 `https://ghproxy.net/`、`https://mirror.ghproxy.com/`、`https://gh-proxy.com/` 等，注意此类公共服务可用性随时间变化，需做成**可在设置中增删改**的列表，不要硬编码唯一一个）。
- 提供"全局代理设置"（HTTP / SOCKS5，host+port+可选认证），所有 DAT 下载走该配置；同时提供"测速"按钮，对各镜像做 HEAD 请求计时并自动排序优先级。
- 允许用户通过 Gitee 上自建的 DAT 镜像仓（社区已有爱好者维护的 DAT 镜像）作为自定义源加入。

---

### 1.2 多格式 DAT 兼容解析

**对标**：RomVault、SabreTools
**优先级：中　｜　预估工作量：中（3–4 天）**

**功能说明**
除现有 Logiqx XML 外，兼容解析：ClrMamePro `.dat` 文本格式、RomCenter `.dat`、MAME `-listxml` 输出、Generic SMDB（HTGD）、Superdat。导入时自动探测格式，统一映射到内部 DAT schema 后入库，用户无感知。

**详细实现方式**

1. **新增模块** `src/core/datfmt/`：
   - `dat_detect.c/h`：格式探测。策略：文件头 64 字节特征嗅探——`<?xml` → XML 系（再按根元素 `datafile` / `mame` 细分 Logiqx vs MAME listxml）；`clrmamepro (` → CMPro 文本；`[CREDITS]`/`[DAT]` 段头 → RomCenter；首行含 `SHA-256`/`Game:` 列头 → SMDB。
   - `dat_parse_cmpro.c/h`、`dat_parse_romcenter.c/h`、`dat_parse_listxml.c/h`、`dat_parse_smdb.c/h`：各格式解析器，输出统一的回调流（`on_game / on_rom(name,size,crc,md5,sha1,status)`），与现有 Logiqx 解析器实现同一接口 `dat_parser_t`（多态：函数指针表）。
2. **内部统一 schema**：维持现有 Logiqx 字段为内部标准；其他格式缺失字段（如 CMPro 无 SHA1 时）置 NULL，入库时校验"至少有 CRC 或 SHA1 之一"，不满足则该条目跳过并计数提示。
3. **CMPro 文本语法**：注意其是类 INI 的 `game ( name "..." rom ( name ... crc ... ) )` 块结构，用递归下降手写解析即可，避免引第三方库。
4. **测试**：收集各格式真实样本（各 2–3 个）放入 `tests/fixtures/datfmt/`，做解析结果快照测试。

**国内网络适配方式**：纯本地功能，无网络依赖。注意国内分享站常见的"魔改 DAT"（字段缺失、编码为 GBK）——解析器需按 UTF-8 → GB18030 顺序自动探测文本编码（可用简单 BOM 检测 + 非法 UTF-8 回退 GB18030，Qt 侧直接用 `QStringConverter`）。

---

### 1.3 MAME 合并集（merged / split / non-merged）完整支持

**对标**：ClrMamePro、Igir
**优先级：中　｜　预估工作量：大（5–8 天）**

**功能说明**
完整支持 MAME 三种 ROM 集组织模式的校验与互转：
- **merged**：parent 与 clone 的 ROM 合并在一个 zip（文件名=parent）。
- **split**：parent/clone 各自一个 zip，clone 只含独有 ROM（依赖 `romof`/`cloneof` 引用 parent 的 ROM）。
- **non-merged**：每个 zip 完全自包含。
用户可指定目标模式，软件在"修复/重建"时自动按模式打包或拆包。

**详细实现方式**

1. **DAT 解析扩展**：MAME listxml 解析器需提取 `machine` 节点的 `cloneof`、`romof` 属性及每个 rom 的 `merge` 属性，建立**依赖图**（parent → clones）。
2. **数据表变更**：`game` 表加 `clone_of TEXT`、`rom_of TEXT`；`rom` 表加 `merge_name TEXT`（merged 模式下该 ROM 在 clone zip 中的别名）。
3. **核心算法**（`src/core/mameset/`）：
   - `set_analyze.c`：给定磁盘上一个 zip，判定其所属 game、当前模式（对比 zip 内文件清单与 parent/clone 期望清单）。
   - `set_rebuild.c`：以"源 zip 池"为输入，按目标模式输出：
     - merged → 把 clone 独有文件（应用 `merge` 改名）并入 parent zip；
     - split → 从 parent zip 抽出 clone 独有文件生成 clone zip；
     - non-merged → clone zip 补齐 parent 中 `romof` 引用的文件。
   - 所有 zip 写操作走"临时文件 + 原子 rename"，失败不留半成品。
4. **压缩后端**：zip 读写建议用 minizip-ng（C 库、zlib 许可、支持 Windows/Linux）；若现有已用 libarchive 亦可，但注意 libarchive 写 zip 时对 entry 顺序可控性差，merged 集对 entry 顺序无硬性要求，可用。
5. **GUI**：库设置中增加"MAME 集模式"选项（三选一），修复任务带模式参数。

**国内网络适配方式**：纯本地功能。注意国内 MAME 玩家常混放三种模式 + CHD，分析报告（见 2.1）中要单独统计"模式混乱"的 zip 数量并允许一键统一。

---

### 1.4 dir2dat：本地 ROM 反向生成 DAT

**对标**：ClrMamePro（dir2dat）、Igir
**优先级：低　｜　预估工作量：小（1–2 天）**

**功能说明**
扫描用户指定目录（或当前库中选中条目），计算每个 ROM 的 CRC32/MD5/SHA1，导出为标准 Logiqx XML DAT 文件，供分享自定义合集（如汉化合集、 hack 合集）给他人校验使用。

**详细实现方式**
1. 复用现有文件扫描 + 哈希计算管线（含 canon_sha1 去头逻辑，导出时可选"原始哈希 / 去头哈希"两种模式并在 DAT header 注释中注明）。
2. 新增 `src/core/datfmt/dat_export_logiqx.c`：按 Logiqx DTD 结构写 XML（`header` 可自定义 name/description/version/author；`game` 节点按目录名或用户编辑的表格生成）。
3. GUI：右键菜单"导出为 DAT…"，弹出条目编辑表格（可改游戏名、批量填厂商/年份）→ 保存文件对话框。
4. 目录内有子目录时，一级子目录 = 一个 game、其中文件 = rom 条目；散文件 = 每文件一个 game（可切换）。

**国内网络适配方式**：纯本地功能。DAT 文件强制 UTF-8 编码输出，游戏名含中文时不需要转义（XML 转义仅处理 `<>&"'`），保证在 ClrMamePro 中能直接读取。

---

### 1.5 DAT 工具箱（格式互转 / 合并 / 过滤导出）

**对标**：SabreTools
**优先级：低　｜　预估工作量：中（3–4 天）**

**功能说明**
独立的 DAT 处理面板：加载一个或多个 DAT，执行格式互转（Logiqx ↔ CMPro ↔ SMDB）、多 DAT 合并去重、按地区/语言/版本过滤后导出子 DAT、导出 fixdat（见 2.1 联动）。

**详细实现方式**
1. 基于 1.2 的统一 parser 接口 + 1.4 的 exporter 接口，天然形成"任意格式进、任意格式出"管线。
2. 合并去重规则：以 (name, size, crc) 或 (sha1) 为键去重，冲突时保留先加载源并记录冲突日志。
3. 过滤条件复用 2.3 的地区/语言/版本评分规则，输出"保留集"DAT。
4. GUI：作为独立对话框（菜单"工具 → DAT 工具箱"），不触碰当前库数据库，纯文件级操作。

**国内网络适配方式**：纯本地功能。可预置"中文汉化版过滤"模板（保留名称含 `Chs`/`Cht`/`汉化`/`简体`/`繁体` 或地区标记为 `China` 的条目）。

---

## 二、ROM 集修复与整理工作流

### 2.1 Fixdat 生成与自动修复

**对标**：ClrMamePro、RomVault
**优先级：高　｜　预估工作量：大（5–7 天）**

**功能说明**
对库做完整性扫描后，生成三类报告：① 缺失 ROM（DAT 有而库里没有）；② 错误 ROM（存在但哈希/尺寸不符，含命名错误但内容正确的"改名即可修复"情形）；③ 多余 ROM。用户可指定一个或多个"源目录"（如下载目录、其他库），软件按哈希自动从源目录补全缺失、修正错误，并把不可识别的文件移入回收库。同时可导出标准 fixdat（仅含缺失条目的 DAT），供外部工具（如 ClrMamePro）接力修复。

**详细实现方式**
1. **新增模块** `src/core/repair/`：
   - `repair_scan.c/h`：遍历 DAT 期望清单 vs 库文件清单（以哈希为主键，文件名为辅），产出 `repair_plan` 结构体数组：`{action: COPY_RENAME|MOVE_FROM_SOURCE|DELETE_TO_RECYCLE|MISSING_UNRESOLVED, src_path, dst_path, rom_entry}`。
   - **改名检测**：库内"多余文件"的哈希若在 DAT 中存在但路径/文件名不符 → 转为 `COPY_RENAME`（实为原子 rename），这是 ClrMamePro 最核心的修复能力。
   - `repair_exec.c/h`：执行计划。源目录建立**哈希索引**（扫描源目录全部文件算哈希，入内存哈希表或临时 SQLite 表），缺失条目按哈希查找源文件 → 复制到目标位置并改名。
   - fixdat 导出复用 1.4 的 Logiqx exporter，仅序列化 `MISSING_UNRESOLVED` 条目。
2. **数据表变更**：无需改主 schema；扫描结果存内存 + 可选导出 JSON/CSV 报告。
3. **执行安全**：所有文件操作先写计划、用户确认预览（列表展示每步操作）后执行；执行全程可取消，已完成步骤不回滚但记录日志。
4. **GUI**：新增"修复向导"三页：扫描结果统计 → 源目录选择 → 计划预览与执行。

**国内网络适配方式**：纯本地功能。针对国内用户从网盘下载的"分卷压缩包嵌套"（zip 套 rar 套散文件）情形，扫描源目录时支持**递归穿透压缩包**（借助 libarchive 流式读取包内文件算哈希，不解压落盘），极大提升从网盘散乱资源补集的效率。

---

### 2.2 ToSort 统一待分拣目录

**对标**：RomVault（ToSort 工作流）
**优先级：高　｜　预估工作量：中（3–4 天）**

**功能说明**
设一个全局"待分拣"目录（ToSort）。用户把新下载的 ROM 无脑丢进去，点"分拣"后软件遍历全部已启用 DAT，按哈希匹配自动把文件分发到对应平台 ROM 库的规范路径；无法匹配的留在 ToSort 并标记原因（未知文件 / 哈希不在任何 DAT / DAT 未启用），支持手动指派平台。可配置"监视模式"：ToSort 目录出现新文件自动触发分拣。

**详细实现方式**
1. **配置项**：`tosort_path`、`tosort_auto_watch (bool)`，存现有设置存储。
2. **核心流程** `src/core/sort/`：
   - `sort_index.c`：加载所有已启用 DAT 的 (sha1/crc+size) → (dat_id, game, rom) 映射，建内存哈希索引（百万级条目用开放寻址哈希表，约几百 MB 内存可控；或落 SQLite 临时库索引）。
   - `sort_exec.c`：遍历 ToSort（含穿透压缩包，复用 2.1 的归档读取），匹配 → 按该 DAT 绑定的平台目录规则生成目标路径 → 原子移动；多 DAT 命中同一文件时按 DAT 优先级（用户可调序）取第一个。
3. **监视模式**：跨平台目录监视——Qt 侧直接用 `QFileSystemWatcher`（core 不依赖 Qt，监视放 GUI/服务层，触发后调 core 的 `sort_exec`）。
4. **GUI**：ToSort 视图（表格：文件 / 大小 / 匹配结果 / 目标平台 / 操作），未匹配项右键"指派到平台"。

**国内网络适配方式**：纯本地功能。针对国内网盘下载特点（文件名常被加前缀广告、`.zip` 被改 `.zi_p` 等），分拣前加"文件名清洗"预处理：仅用于**探测**的归一化（去广告后缀、还原扩展名），哈希匹配仍以真实内容为准，清洗只影响目标命名。

---

### 2.3 1G1R 智能筛选（一游戏一 ROM）

**对标**：Igir、oxyromon
**优先级：高　｜　预估工作量：中（4–5 天）**

**功能说明**
对同一游戏的多地区/多版本/多修订 ROM，按用户自定义优先级自动选出"最优一个"保留，其余移入回收库或标记。优先级维度可排序：地区 > 语言 > 版本号 > 修订号 > 正式版优先（排除 Beta/Demo/Sample/Proto）。支持按平台覆盖全局规则。

**详细实现方式**
1. **分组**：利用 DAT 的 parent/clone 关系（Logiqx 的 `cloneof`，No-Intro DAT 均带）分组；无 cloneof 时用名称归一化（去括号标签）做兜底分组。
2. **标签解析** `src/core/onegr/tags.c`：从文件名括号标签解析结构化信息，正则表示例：
   - 地区：`(China)` `(Japan)` `(USA)` `(Europe)` `(World)` `(Asia)`…
   - 语言：`En` `Ja` `Zh` `Chs` `Cht`…（No-Intro 新版语言标签）
   - 版本：`(v1.2)` `(Rev A)` `(Rev 1)`
   - 状态：`(Beta)` `(Proto)` `(Demo)` `(Sample)` `(Unl)` `(Pirate)` `(Hack)` `(Translated)` —— 解析结果存入库表 `rom_tag`（game_id, tag_type, tag_value）。
3. **评分算法** `onegr/score.c`：每个候选 ROM 按用户优先级向量计算加权分；伪代码：
   ```
   score = Σ weight_i * rank_i(rom)
   rank_region: 用户地区表中的位次（越靠前分越高）
   rank_version: 版本号/修订号语义比较（v1.10 > v1.9，需按数字段比较，非字典序）
   状态惩罚: Beta/Proto/Demo 直接降权到最低档，(Hack)/(Pirate) 默认排除可选开关
   ```
4. **执行**：`keep_winner`（移其余入回收库，可恢复）或 `mark_only`（仅打标记列）。
5. **数据表变更**：
   ```sql
   CREATE TABLE onegr_rule (
     id INTEGER PRIMARY KEY,
     scope TEXT NOT NULL,          -- 'global' 或平台 id
     dim TEXT NOT NULL,            -- 'region'/'lang'/'version'/'status'
     value TEXT NOT NULL,
     rank INTEGER NOT NULL
   );
   ```
6. **GUI**：规则编辑器（地区列表拖拽排序）+ 每条游戏的"候选对比"视图。

**国内网络适配方式**：纯本地功能，但**默认规则按国内玩家偏好预置**：地区顺位 `China → World → Japan → USA → Europe → Asia → …`；语言顺位 `Chs → Cht → Zh → En → Ja → …`；汉化标签 `(Translated)` 且目标语言含中文时加权最高。预置"汉化优先"一键开关。

---

### 2.4 多 ROM 库并行管理与快速切换

**对标**：RomVault（多 RomRoot）
**优先级：中　｜　预估工作量：中（2–3 天）**

**功能说明**
支持注册多个独立 ROM 库（如"主力库""NAS 库""外出便携库"），每库独立数据库与配置，主界面下拉即切换；库可离线（路径不可达时只读浏览元数据，操作禁用）。

**详细实现方式**
1. **配置**：`libraries.json`（全局配置目录下）：`[{id, name, root_path, db_path, last_open_at}]`。
2. **core 改造**：把现有单库连接句柄封装为 `lib_ctx_t`，所有 core API 显式传 ctx（若现状是全局单例，这是主要改造点）；`lib_open(path)` / `lib_close(ctx)`。
3. **离线检测**：打开时 `stat(root_path)` 不可达 → 置 `read_only` 标志，GUI 置灰写操作按钮。
4. **GUI**：主窗口顶部库切换器 + "库管理"对话框（新增/移除/重命名/打开所在目录）。

**国内网络适配方式**：纯本地功能。针对国内用户 NAS（如群晖/威联通，用户本人有 QNAP）挂载 SMB/WebDAV 的场景：库路径支持 UNC（`\\nas\roms`），并在打开时做可达性探测与超时提示（避免 GUI 卡死——探测放工作线程）。

---

### 2.5 全库完整性定期校验（bit-rot 防护）

**对标**：oxyromon
**优先级：中　｜　预估工作量：小-中（2–3 天）**

**功能说明**
后台低优先级任务，定期对全库文件重算哈希并与数据库记录比对，发现"静默损坏"（磁盘位衰减、坏块）的文件，生成报告并支持一键移入回收库 / 从源目录重导。支持断点续做（记录上次校验到的文件位置）。

**详细实现方式**
1. **任务**：复用统一任务框架（6.2），`verify_all` 任务类型；限速（可设 I/O nice / 每次读块间 sleep）避免影响系统使用。
2. **数据表变更**：
   ```sql
   CREATE TABLE verify_state (
     id INTEGER PRIMARY KEY CHECK (id=1),
     last_file_id INTEGER,
     last_run_at INTEGER,
     files_checked INTEGER,
     files_failed INTEGER
   );
   ```
   文件表加 `last_verified_at INTEGER`。
3. **调度**：手动触发 + 可选"每次启动时若距上次校验 > N 天则提示"。
4. **报告**：失败清单导出 CSV；与 2.1 修复流程联动（"从源目录修复这些文件"）。

**国内网络适配方式**：纯本地功能。NAS 场景下提供"仅校验本地缓存哈希不一致的文件"快速模式，避免对 SMB 全量重读。

---

## 三、格式转换与压缩处理

### 3.1 CHD 光盘格式批量转换与校验

**对标**：Igir、oxyromon、ClrMamePro
**优先级：高　｜　预估工作量：中-大（4–6 天）**

**功能说明**
支持 cue/bin、gdi、iso ↔ CHD（v5）的无损互转与批量队列；读取 CHD 元数据（版本、内部 SHA1、轨道布局）用于 Redump/MAME DAT 的 CHD 条目匹配；转换前后做哈希一致性校验。

**详细实现方式**
1. **依赖选型（两种路线，建议 A）**：
   - **A. 静态链接 `libchdr`**（MAME 官方 CHD 库，BSD 许可）：直接读写 CHD、提取头信息与数据 SHA1。Windows/Linux 均可编译，需一并链接 zlib、lzma、zstd、FLAC（CHDv5 用 FLAC 压音轨）。工作量集中在 CMake 集成。
   - **B. 外挂 `chdman` 可执行文件**：core 以子进程调用并解析 stdout 进度；优点是零链接依赖，缺点是用户需自备 chdman 或随包分发（MAME 的 chdman 许可为 BSD-3，可再分发）。
   - 落地建议：先实现 B 打通流程（1 天），A 作为后续优化。
2. **模块** `src/core/chd/`：`chd_info.c`（读元数据）、`chd_convert.c`（转换任务节点，输入输出路径+进度回调）。
3. **DAT 匹配**：CHD 条目在 MAME/Redump DAT 中以 `<disk sha1="...">` 表示——这里的 sha1 是 **CHD 头内封装的 data sha1**，不是文件 sha1。导入/校验流程对 `.chd` 文件必须走"读头取 data sha1"而非整文件哈希。文件表加 `kind` 列（`rom|disk`）与 `disk_sha1` 列。
4. **GUI**：转换任务进任务面板；详情页对 CHD 显示版本/压缩/轨道信息。

**国内网络适配方式**：纯本地功能。随 Windows 安装包分发 chdman.exe 时注意走自有下载渠道（放 Gitee Release，避免 GitHub 直连下载失败）。

---

### 3.2 更多压缩与主机格式支持（7z-zstd / RVZ / CSO / NSZ / WUA）

**对标**：Igir、RomVault
**优先级：中　｜　预估工作量：中（3–5 天）**

**功能说明**
导入与校验管线识别并正确处理：7z（含 zstd 压缩法）、rar（只读）、RVZ（NGC/Wii 无损压缩格式）、CSO（PSP）、NSZ（Switch）、WUA（WiiU）。这些格式做**容器内原始镜像哈希**校验（与 Redump/No-Intro DAT 对齐），而非容器文件哈希。

**详细实现方式**
1. **7z/rar**：libarchive 启用 7z/rar 读支持（确认编译选项）；zstd 压缩法的 7z 需 libarchive ≥ 3.6 或直接用 7zip 官方 SDK（lzma-sdk，公共领域）封装读接口。
2. **RVZ**：格式为 Dolphin 定义（MIT），结构 = 头 + 压缩块表；实现只读解析器提取原始 ISO 流算哈希。可参考 Dolphin 源码 `DiscIO/RVZ`（移植读路径即可，约 1k 行）。
3. **CSO**：结构简单（`CISO` 头 + 块索引 + zlib 块），自行实现解压流（<300 行）。
4. **NSZ**：本质是 zstd 块压缩的 NSP + 自定义头（开源，可参考 nsz 项目，MIT）；实现只读哈希流。
5. **架构**：统一抽象 `rom_stream_t`（`open/read/seek/close`），所有格式各实现一个 provider，哈希计算层无感知——这是关键重构点，把现有"普通文件 / zip / 7z"的特判代码收敛到同一接口。
6. **DAT 对齐**：在 DAT 解析时识别条目的 `header`/格式提示，校验时选择对应 stream provider 产出的"原始镜像哈希"。

**国内网络适配方式**：纯本地功能。国内 Switch/PSVita 资源常见 NSP/XCI 混放，识别失败时给出明确提示文案（"该格式暂不支持深度校验，已按普通文件处理"）。

---

### 3.3 TorrentZip 标准化重打包

**对标**：ClrMamePro、RomVault
**优先级：中　｜　预估工作量：小-中（2–3 天）**

**功能说明**
将 zip 按 TorrentZip 规范重打包：条目按文件名（小写、字典序）排序、统一用 deflate 级别 9、写入固定注释 `TORRENTZIPPED-XXXXXXXX`（XXXXXXXX = 内容 CRC），使相同内容在任何机器上重打包后字节完全一致，便于 P2P 分发校验。

**详细实现方式**
1. **算法**（`src/core/tzip/`）：
   - 解压原 zip 全部条目到内存/临时目录；
   - 排序键：entry 名转小写后的字节序；
   - 逐条 deflate level 9 写入，**不携带任何时间戳/额外字段**（统一为 DOS 时间 1980-12-24 23:32）；
   - 全部条目 CRC 拼接后计算总 CRC，写入 archive comment `TORRENTZIPPED-%08X`。
2. 用 zlib/minizip-ng 手写写路径（libarchive 对 comment 与 entry 顺序控制不足，不建议用）。
3. **任务**：批量转换（原地/输出到新目录二选一），完成后校验：重读新包验证 comment CRC 与逐条 CRC。
4. **GUI**：库右键"标准化为 TorrentZip"，显示预计节省时间提示（大库耗时较长）。

**国内网络适配方式**：纯本地功能。国内 PT/网盘圈分发的 ROM 包有相当比例为 TorrentZip，支持后可直接参与校验互通。

---

### 3.4 批量压缩格式转换（ZIP ↔ 7z）

**对标**：Igir、oxyromon
**优先级：低　｜　预估工作量：小-中（2–3 天）**

**功能说明**
整库或选定范围批量在 zip / 7z（lzma2 或 zstd）之间转换，自定义压缩级别；转换流程"解→校验原哈希→重打包→再校验→删除原文件"全程原子化，任何一步失败保留原文件。

**详细实现方式**
1. 复用 3.2 的 `rom_stream_t` 读 + 3.3 的 zip 写路径 + libarchive 的 7z 写路径。
2. **事务化**：每个文件一个事务：临时目录产出新文件 → 流式重读校验内部 ROM 哈希（DAT 有记录时比对）→ 原子替换。任务级支持取消（已完成的保留）。
3. **压缩参数**：7z-zstd level 1–22 可配，默认 19；提示 zstd 对 ROM 类已压缩内容收益有限。
4. **GUI**：转换向导（范围选择 → 目标格式 → 级别 → 预览受影响的文件数与预计体积变化）。

**国内网络适配方式**：纯本地功能。

---

## 四、补丁与增强资源管理

### 4.1 多格式补丁自动应用（IPS/BPS/UPS/PPF/xdelta）

**对标**：Igir
**优先级：中　｜　预估工作量：中（4–5 天）**

**功能说明**
用户把补丁文件（IPS/BPS/UPS/APS/PPF/xdelta）放入补丁库或拖入界面，软件自动按"文件名匹配 + 补丁内嵌源哈希校验"匹配对应 ROM，批量打补丁生成新 ROM，产物自动入库并建立"基础 ROM ↔ 补丁 ↔ 产物"关联；打补丁前校验源哈希、打后校验目标哈希（BPS/UPS 格式自带目标校验和）。

**详细实现方式**
1. **补丁核心** `src/core/patch/`：
   - IPS：格式简单（`PATCH` 头 + 记录块 + `EOF`），手写 <200 行。
   - BPS：参考 byuu 的 beat / 开源 Flips（GPLv3——注意许可，若项目整体 MIT 则**自行按 BPS 规范实现**，规范公开，工作量约 500 行，含 CRC32 校验与 varint 编码）。
   - UPS：类似 BPS 更简单（XOR 差分）。
   - xdelta：直接链接官方 `xdelta3`（Apache-2.0 后有 GPL 版本，注意选许可兼容的版本或自行实现 VCDIFF 解码——VCDIFF 即 RFC 3284，自行实现解码端约 600 行）。
   - PPF：老式 PSX 补丁格式，手写 <200 行。
   - 统一接口：`patch_apply(src_stream, patch_stream, dst_stream) -> result(含校验信息)`。
2. **匹配逻辑**：补丁元数据表记录 `source_sha1`（BPS/UPS 可从补丁内解析；IPS 无内嵌哈希则靠文件名匹配 + 用户确认）。
3. **数据表变更**：
   ```sql
   CREATE TABLE patch (
     id INTEGER PRIMARY KEY,
     file_path TEXT NOT NULL,
     fmt TEXT NOT NULL,
     source_sha1 TEXT,
     target_sha1 TEXT,
     base_game_id INTEGER,
     product_game_id INTEGER,
     note TEXT
   );
   ```
4. **GUI**：详情页"补丁"标签页：可用补丁列表 → 一键应用 → 产物作为该游戏的子条目显示（带"已打补丁"徽标）；批量模式：对整个补丁库扫描并生成应用计划预览。

**国内网络适配方式**：纯本地功能。国内汉化补丁大量为 IPS/xdelta 且文件名含中文，匹配逻辑对中文文件名做 NFC/NFD 归一化（Linux 与 Windows 文件系统 Unicode 规范化差异）。

---

### 4.2 补丁版本化管理与切换

**对标**：无直接对标（现有工具多为一次性应用）
**优先级：中　｜　预估工作量：小-中（2–3 天）**

**功能说明**
同一游戏的多个补丁（如汉化 v1.0 / v1.1 / 修复补丁）以版本树管理：记录每个产物对应的"基础 ROM + 补丁链"，可随时切换到任一版本作为"当前使用版本"（导出前端时只导出当前版本），旧版本保留不重复占空间（基于内容寻址存储，相同块去重）。

**详细实现方式**
1. 数据模型：`patch` 表（4.1）+ `game` 表加 `active_variant_id`；`variant` 概念 = 一次 patch 应用的产物记录（含补丁链 JSON）。
2. **内容寻址存储（CAS）**：产物文件写入 `store/sha1/xx/xxxx...`，库目录中只放硬链接（Windows 上 NTFS 硬链接 / Linux 硬链接，跨盘回退复制）——相同内容天然去重。
3. **切换**：改 `active_variant_id` + 更新库目录链接指向，秒级完成。
4. **GUI**：详情页版本下拉 + 变更记录时间线。

**国内网络适配方式**：纯本地功能。

---

### 4.3 MSU-1 / CD 音轨增强包整合

**对标**：零散社区工具
**优先级：低　｜　预估工作量：小（1–2 天）**

**功能说明**
识别 SNES MSU-1 增强包（`<romname>.msu` + `<romname>-N.pcm` 音轨组）与 PCE-CD / Sega-CD 的音轨替换包，自动关联到对应 ROM 条目，导出 ES-DE / RetroArch 配置时自动携带关联文件。

**详细实现方式**
1. **识别规则**：同目录下与 ROM 同主名的 `.msu`/`.pcm` 文件组；或 `msu1/<romname>/` 目录约定。
2. **数据表**：`game` 加 `enhancement_path TEXT`（指向增强包目录/主文件）。
3. **导出联动**：ES-DE 导出模板中若存在增强包，输出对应 hack 版条目或附带说明文件；RetroArch 导出时复制 `.msu+.pcm` 组。
4. 校验：对音轨包只做存在性与数量校验，不纳入 DAT 哈希体系（音轨包无权威 DAT）。

**国内网络适配方式**：纯本地功能。

---

## 五、校验与元数据增强

### 5.1 多哈希并行计算（CRC32/MD5/SHA1/SHA256）

**对标**：全部主流工具
**优先级：中　｜　预估工作量：小（1–2 天）**

**功能说明**
文件扫描时单次 I/O 并行算出四种哈希并全部入库；DAT 匹配时自动选用 DAT 中存在的哈希字段（老 DAT 只有 CRC、新 DAT 有 SHA1/SHA256）；UI 上可查看任一文件的完整哈希组。

**详细实现方式**
1. **数据表变更**：`file`/`rom` 表加 `md5 TEXT`、`sha256 TEXT`（crc32 与 sha1 已有）；加迁移逻辑（`PRAGMA user_version` 版本化迁移）。
2. **哈希管线**：现有哈希计算改为"流式扇出"——读一块数据同时喂给 4 个 hash context（zlib crc32、自实现或 mbedTLS 的 md5/sha1/sha256；mbedTLS 为 Apache-2.0，许可友好且 Windows/Linux 均好编）。
3. **匹配层**：`dat_match.c` 按 DAT 条目可用字段优先级 `sha256 > sha1 > md5 > crc+size` 选取比对键。
4. **性能**：四哈希并行相比单 SHA1 的 CPU 开销约 +60%，但磁盘 I/O 仍是瓶颈，实测影响小；提供设置项"仅计算 DAT 需要的哈希"以提速。

**国内网络适配方式**：纯本地功能。

---

### 5.2 CHD 元数据深度校验（版本/内部哈希）

**对标**：ClrMamePro
**优先级：中　｜　预估工作量：随 3.1 一并落地（+1 天）**

**功能说明**
在 3.1 基础上：校验 CHD 的 codec 组合是否合规（如 hunks 大小、音轨 FLAC）、CHD v4→v5 升级转换（MAME 新版本只认 v5 的部分特性）、与 DAT 中 `<disk>` 条目的 data sha1 精确匹配。

**详细实现方式**
1. `chd_info` 扩展：输出版本号、hunk 大小、总逻辑大小、data sha1、metadata tags。
2. **v4→v5 升级**：libchdr 写路径（或 chdman copy）实现，加入批量任务。
3. **校验状态机**：`OK / VERSION_OLD / HASH_MISMATCH / CORRUPT`，GUI 用颜色徽标区分。

**国内网络适配方式**：纯本地功能。

---

### 5.3 自定义 ROM 头规则（去头长度按平台可配）

**对标**：无直接对标（现有工具头规则硬编码）
**优先级：低　｜　预估工作量：小（1 天）**

**功能说明**
canon_sha1 的去头长度（如 NES 16 字节 iNES 头、SNES 512 字节 copier 头）从硬编码改为按平台可配置，用户可为小众平台/自制格式自定义头规则，并选择"校验时同时计算去头与不去头两种哈希"。

**详细实现方式**
1. **数据表**：`platform` 表加 `header_size INTEGER DEFAULT 0`、`header_mode TEXT DEFAULT 'strip'`（`strip|keep|both`）。
2. 哈希管线按平台配置决定是否产出 `canon_sha1`。
3. **GUI**：平台设置页数字输入框 + 说明提示（预置常见平台默认值表）。

**国内网络适配方式**：纯本地功能。

---

### 5.4 DAT 命中信息的展示与导出

**对标**：ClrMamePro（ROM 详情里的 DAT 字段面板）、Igir（报告中打印标准名）
**优先级：中　｜　预估工作量：小（1–2 天）**

**功能说明**
目前命中 DAT 只写回 `rom_status`、`roms.dat_id`、`roms.dat_name` 三个字段，用户在界面上看到的只有「已校验」。命中之后其实还能给出很多有用信息，值得在详情页与导出模板里显式呈现：

1. **标准 ROM 名**（`roms.dat_name`）：已经是「导入时按 DAT 标准名重命名」的依据，详情页应直接显示，并允许一键「改为标准名」。
2. **来源 DAT 的名称与版本**（`dats.name` / `dats.version`，如 `Nintendo - Nintendo Entertainment System` + `2023.11.23`）：用户据此判断结论是否可信、是否需要更新索引。
3. **校验结论的细分**：`good` / `baddump`（已知坏 dump，界面上加「已知坏 dump」徽标与说明）/ `unknown`，以及「未校验」的原因（该平台未导入 DAT / 哈希与任何条目都不符 / 压缩包内多文件无法判定主 ROM）。
4. **MAME 结构字段**（`dat_entries.cloneof` / `romof` / `merge_name`）：街机包里说明「这是某父 ROM 的 clone」「与父包共用哪些 ROM」，为将来的合并/拆分做准备。
5. **命中依据**（sha1 / md5 / crc32 + size 中的哪一个）：排查「为什么这条命中了那条没命中」时最省事的信息，可放进详情页的折叠区。
6. **导出模板变量**：`%dat_name%`（标准 ROM 名）、`%dat_source%`（来源 DAT 名，`games.dat_source` 已有）、`%dat_version%`、`%rom_status%`，让前端清单/自定义命名模板能直接使用校验结论。

**详细实现方式**
1. `store_detail` 已经带 `dat_matches`（按 sha1→md5→crc32 查询），补 `dat_version`（`RhDatMatch` 已有该字段）与「命中依据」到视图结构，GUI 详情页新增「DAT」小节。
2. 导出侧在 `export.c` 的变量表里补 `%dat_version%`、`%rom_status%`、`%dat_source%`（`dat_source` 已有变量），并在 `es.conf` 等模板里作为可选字段说明。
3. 批量「按标准名重命名」复用导入时的 `RH_IMPORT_NAMES_DAT` 改名逻辑，单独抽成一次性维护操作。
4. 「未校验原因」由 `store_games_reapply_dat_status` 的判定过程顺带记录（例如在 `games` 侧不加列，改为详情页实时计算），避免为了展示再改表。

**国内网络适配方式**：纯本地功能；DAT 版本号对判断「国内整合包是否老旧」特别有用。

---

## 六、批量自动化与体验增强

### 6.1 可配置的文件名与目录结构模板

**对标**：Igir（--output 模板）
**优先级：中　｜　预估工作量：中（2–3 天）**

**功能说明**
导入/修复/导出时的目标路径由模板驱动，支持变量：`{platform}` `{manufacturer}` `{name}` `{region}` `{version}` `{year}` `{genre}` `{extension}` 等，目录层级任意组合（如 `{platform}/{region}/{name}.{ext}`）。模板按平台可覆盖全局默认。

**详细实现方式**
1. **模板引擎** `src/core/tpl/`：词法扫描 `{var}`，查表替换；非法变量保留原文并告警；路径分隔符统一 `/`，落盘前转平台分隔符并做**非法字符清洗**（Windows 禁用的 `<>:"|?*` 与控制字符 → 替换为 `_`，保留 Unicode）。
2. **变量来源**：DAT 元数据 + 标签解析结果（2.3 的 tags）+ 文件自身信息。
3. **冲突处理**：目标已存在且哈希不同 → 自动追加 ` (2)`；提供"预览重命名计划"再执行。
4. **GUI**：设置页模板编辑框 + 实时示例预览（用库中真实条目渲染示例路径）。

**国内网络适配方式**：纯本地功能。预置中文友好模板（游戏名保留中文不转拼音）；Windows 长路径（>260 字符）自动启用 `\\?\` 前缀或截断告警（C 侧用 `GetLongPathNameW`/宽字符 API）。

---

### 6.2 统一任务队列与持久化恢复

**对标**：RomVault
**优先级：中　｜　预估工作量：中（3–4 天）**

**功能说明**
所有长耗时操作（导入、校验、修复、转换、分拣、打补丁）统一进入任务队列：支持排队、暂停、继续、取消、后台运行；任务进度与中间状态持久化到 SQLite，程序崩溃/重启后可从未完成任务断点恢复；GUI 提供全局任务面板（进度、速度、ETA、日志）。

**详细实现方式**
1. **任务框架** `src/core/task/`：
   - `task_t`：`{id, type, state, progress, payload_json, checkpoint_json}`；
   - 每种任务实现 `run(ctx, checkpoint) / pause / serialize_checkpoint` 接口；checkpoint 记录"已处理到第 N 个文件 + 累计统计"，恢复时跳过已完成部分（对文件操作类任务天然幂等）。
2. **持久化**：`task` 表，状态机 `QUEUED→RUNNING→PAUSED→DONE/FAILED/CANCELLED`；启动时扫描非终态任务提示"是否恢复"。
3. **并发**：单写多读——文件操作任务串行执行（避免磁盘竞争），哈希计算内部多线程（线程池 = min(4, 核数)）。
4. **GUI**：底部任务条 + 独立任务窗口（QTableView + 每任务日志查看）。

**国内网络适配方式**：纯本地功能。

---

### 6.3 多碟 m3u 生成增强（CHD/多轨/PS2）

**对标**：Igir
**优先级：低　｜　预估工作量：小（1 天，在现有 m3u 功能上扩展）**

**功能说明**
在现有多碟 m3u 基础上：支持 CHD 单文件多碟、多轨 cue/bin 光盘、PS2 DVD9 双碟等场景的碟号识别与 m3u 生成；识别不到碟号时用"文件名差异最小编辑距离"聚类兜底。

**详细实现方式**
1. **碟号解析正则扩充**：`(Disc|Disk|CD|DVD|碟|盘)\s*[-_]?\s*(\d+)`、`(?i)(disc|disk|cd)[ _-]?([0-9a-z])`、日文`ディスク`等。
2. **聚类兜底**：同目录文件主名去除碟号部分后哈希分桶，桶内按碟号排序生成 m3u。
3. **m3u 内容**：相对路径逐行列出（首行可加 `#MULTIDISC` 注释，兼容 RetroArch）。
4. **联动**：导出 ES-DE 时对多碟游戏只暴露 m3u 条目，隐藏单碟文件（`.m3u` + 将碟文件移入 `.hidden`/同名子目录的策略可配置）。

**国内网络适配方式**：纯本地功能。识别规则覆盖中文"碟/盘"标签。

---

## 七、国内生态专属适配

### 7.1 中文 ROM 命名规范识别（汉化版/同人版）

**优先级：中　｜　预估工作量：小-中（2 天）**

**功能说明**
提升对国内分享站资源命名的识别率：识别"汉化版""简体/繁体""v1.2 修正版""XX汉化组"等中文标签，映射到地区/语言/版本字段参与 1G1R 评分与命名模板；常见广告前缀/站名后缀自动清洗（仅影响显示与目标命名，不影响哈希）。

**实现要点**
1. 中文标签词典（内置 + 用户可编辑的 `zh_tags.json`）：`汉化|简体|繁体|中文|修正版|最终版|完全版` → 语言/状态标签。
2. 站名噪音模式表（正则列表，用户可编辑）：`^\[.*?(下载|游戏|ROM).*?\]`、`【.*?】`、`@.*?$` 等，匹配后从显示名剥离。
3. 与 2.3 评分规则打通：含中文语言标签的条目在"汉化优先"模式下直接置顶。

### 7.2 网盘资源批量导入辅助

**优先级：低　｜　预估工作量：小（1–2 天）**

**功能说明**
针对百度网盘/天翼云/夸克下载产物的常见形态（多层嵌套压缩包、分卷压缩、`001/002` 分卷、同名 `_（1）` 副本），提供"导入前预处理"：自动合并分卷、穿透嵌套包、识别并去重网盘自动改名副本。

**实现要点**
1. 分卷识别：`.zip.001/.z01/.part1.rar` → 交给 libarchive/7z 以多卷模式打开（libarchive 对 rar 分卷支持有限，rar 分卷建议仅提示用户先解压）。
2. `_（1）` 副本：同名同尺寸文件哈希一致 → 静默去重；不一致 → 都保留并标记。
3. 与 2.2 ToSort 流程串联：先预处理再分拣。

### 7.3 国内元数据与媒体源接入

**优先级：低　｜　预估工作量：中（3–4 天）**

**功能说明**
游戏元数据（中文名、简介、封面、截图、视频预览）刮削源在 ScreenScraper / TheGamesDB / IGDB 之外，增加国内可达源或本地媒体包导入（社区整理的媒体合集），刮削失败自动降级源。

**实现要点**
1. **刮削器抽象** `src/core/scrape/`：`scraper_t` 接口（`search(game_key) / fetch_media(id, types)`），ScreenScraper 优先（其 API 国内基本可达），失败降级 IGDB（需代理）、再降级本地媒体包目录匹配。
2. **本地媒体包**：约定目录结构 `media/<platform>/<gamename>/{boxart,screenshot,video}.<ext>`，导入时按游戏名归一化匹配。
3. **代理设置**与 1.1 的全局代理复用。
4. 媒体缓存：下载后存 `cache/media/`，键 = sha1(url)，避免重复下载。

---

## 八、落地优先级路线总表

| 梯队 | 功能 | 编号 | 预估工作量 | 主要依赖 |
|---|---|---|---|---|
| **P0 核心竞争力** | 内置 DAT 源订阅+国内镜像 | 1.1 | 3–5 天 | 下载模块、代理设置 |
| | Fixdat 生成与自动修复 | 2.1 | 5–7 天 | 哈希索引、归档穿透 |
| | ToSort 待分拣目录 | 2.2 | 3–4 天 | DAT 全局哈希索引 |
| | 1G1R 智能筛选 | 2.3 | 4–5 天 | 标签解析、评分算法 |
| | CHD 转换与校验 | 3.1 | 4–6 天 | libchdr / chdman |
| **P1 专业度完善** | 多哈希体系 | 5.1 | 1–2 天 | mbedTLS |
| | 补丁自动应用 | 4.1 | 4–5 天 | 各补丁格式实现 |
| | 多格式 DAT 解析 | 1.2 | 3–4 天 | parser 接口抽象 |
| | MAME 合并集 | 1.3 | 5–8 天 | minizip-ng、依赖图 |
| | 多库管理 | 2.4 | 2–3 天 | core ctx 改造 |
| | 全库校验 | 2.5 | 2–3 天 | 任务框架 |
| | 新压缩/主机格式 | 3.2 | 3–5 天 | rom_stream_t 重构 |
| | TorrentZip | 3.3 | 2–3 天 | zip 手写写路径 |
| | 补丁版本管理 | 4.2 | 2–3 天 | CAS 存储 |
| | CHD 深度校验 | 5.2 | +1 天 | 3.1 |
| | 文件名模板 | 6.1 | 2–3 天 | 模板引擎 |
| | 任务队列持久化 | 6.2 | 3–4 天 | task 框架 |
| | 中文命名识别 | 7.1 | 2 天 | 标签词典 |
| **P2 长尾体验** | dir2dat | 1.4 | 1–2 天 | exporter |
| | DAT 工具箱 | 1.5 | 3–4 天 | 1.2+1.4 |
| | 批量压缩转换 | 3.4 | 2–3 天 | 3.2+3.3 |
| | MSU-1 整合 | 4.3 | 1–2 天 | — |
| | 自定义头规则 | 5.3 | 1 天 | — |
| | m3u 增强 | 6.3 | 1 天 | — |
| | 网盘导入辅助 | 7.2 | 1–2 天 | 2.2 |
| | 国内元数据源 | 7.3 | 3–4 天 | scraper 抽象 |

**建议实施顺序**：P0 全部 → 5.1/6.2（基础设施类先行）→ 1.2 → 1.3 → 3.2 → 4.1 → 其余按表。

---

## 九、给开发 AI 的整体实现约束

1. **架构纪律**：所有新功能落在 core（纯 C11、不依赖 Qt）/ cli / gui 三层对应位置；网络与 GUI 相关代码不得下沉到 core 的纯算法模块（core 内 HTTP 客户端如确需存在，用 libcurl 并保持可裁剪编译开关）。
2. **数据库变更必须走版本化迁移**：`PRAGMA user_version` 递增 + `migrations/000N_xxx.sql`，启动时自动执行未应用的迁移，禁止直接改建表语句了事。
3. **许可合规**：项目 MIT。可静态链接：zlib（zlib）、minizip-ng（zlib）、mbedTLS（Apache-2.0）、libchdr（BSD）、lzma-sdk（PD）、zstd（BSD）。**避免 GPLv3 代码进入 core**（如 Flips 源码不可直接抄，按公开规范自行实现 BPS）。
4. **所有文件写操作必须原子化**：临时文件 + rename；任何批量任务可取消、失败不留半成品。
5. **跨平台**：Windows 走宽字符 API（`wchar_t` 路径），路径内部统一 UTF-8；中文文件名 NFC 归一化；长路径处理（见 6.1）。
6. **网络功能统一走全局代理与镜像配置**，禁止在单个功能里硬编码镜像地址；镜像列表外置为可编辑 JSON。
7. **每项 P0/P1 功能需配**：`tests/` 下单元测试（哈希、解析器、评分算法、补丁算法用公开测试向量，如 BPS 用已知样本对）+ 真实样本 fixture。
8. **性能基线**：百万级 ROM 条目的哈希索引内存占用 < 1GB；单文件哈希吞吐 ≥ 磁盘连续读速的 90%；UI 线程永不阻塞（所有 I/O 在线程池）。
