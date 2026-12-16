# 文件 / 目录导入规则（开发参考）

本文件固化「拖入目录」「导入文件…」两条入口的分类与落盘规则，是
`src/core/import.c`、`src/gui/window-main.cpp` 的验收依据。规则编号 R1–R28
与逐条核对时的编号一致；已实现 / 待实现分别标注。

- 入口一：拖入目录 → `rh_import_plan_scan(rules, dir, &err)`
- 入口二：导入文件/多选文件 → `rh_import_plan_scan_files(rules, dir, names, n, &err)`

---

## 1. 总流程

```
预扫描（只读）              →  平台判定        →  查重        →  冲突检测   →  确认框   →  执行（写盘/写库）
rh_import_plan_scan*           resolve_platform   detect_dups   detect_collisions   GUI        rh_import_execute
```

1. **预扫描只读**：不建目录、不复制、不写库；`target_exists` 只做存在性探测。
2. 前端拿到计划后调用 `rh_import_plan_set_root(plan, 库根)`，用真实库根重算
   `target_exists`。
3. 平台未定的条目在 GUI 弹「指定平台」框（可多个），全部定完后才继续。
4. 查重（带进度框，可取消）→ 冲突检测 → 「确认导入」框 → 工作线程执行。
5. 执行阶段零交互：逐条目复制 + 原子改名 + 单事务写库，失败回滚该条并继续后续。

---

## 2. 扫描规则

| 编号 | 规则 | 状态 |
| --- | --- | --- |
| R1 | 预扫描只读：不创建目录、不复制文件、不改库。 | 已实现 |
| R2 | 递归深度上限 8 层（`depth < 8`），超过则不再下钻。 | 已实现 |
| R3 | 目录项按**原始字节**排序，保证计划稳定、可复现，不受编码解码影响。 | 已实现 |
| R4 | **隐藏项一律跳过**：文件名或目录名以 `.` 开头（含 `.trash`、`.DS_Store`）。目录遍历阶段跳过，且不计入统计。用户**显式选中的单个文件**不受此限（用户已明确指定）。 | 已实现 |
| R5 | 每个名字保留「显示名 + 原始字节」两份：显示名用于 UI 与入库（UTF-8 / GB18030 推测 / `%XX` 转义兜底），原始字节用于定位磁盘真实文件。**绝不因编码推测重命名来源文件**。 | 已实现 |
| R6 | 单文件分类优先级：复合后缀 → 归档（.zip/.rar/.7z）→ **ROM → 媒体** → 补丁 → 未知。ROM 优先于媒体：`.md` 既是 Mega Drive 映像又在 `[media_suffix_rules]` 的 `intro` 里，按 ROM 处理才不会把 Sega ROM 当介绍文本。 | 已实现 |
| R7 | 未知扩展名（`.txt`、`.xyz` 等）计入 `skipped_unknown`，不生成条目。 | 已实现 |
| R8 | 媒体文件（covers/screenshots/videos/marquees/miximages/intro/patcher 目录内）归入当前游戏条目，计入 `files_scanned`。**单独出现在顶层**的媒体文件走 R9 判定。 | 已实现 |
| R9 | **歧义文件交互**：单独出现的 `.pkg`、单独的补丁（`.ips/.bps/.xdelta` 等）、单独的媒体文件，必须让用户指定「这是个游戏」还是「这是补丁/媒体」。详见 §5。 | 已实现 |
| R10 | 目录内**有补丁文件**或**有媒体子目录** → 整目录视为**一个游戏**（`split_files = FALSE`）。 | 已实现 |
| R11 | 否则目录按「**一个文件一条游戏**」拆分（`split_files = TRUE`），并对非媒体子目录递归。用于装多个 ROM 的合集目录不被粘成一条。 | 已实现 |
| R12 | 目录名是平台名时当「容器」（里面每个文件各成一条游戏）的条件：**无补丁文件、无媒体子目录、且 ROM+归档计数 ≥ 2**。否则仍按整目录一个游戏处理。 | 已实现 |
| R13 | 条目名：目录条目用目录名；单文件条目用**去扩展名的主名**（避免产生 `xxx.zip/` 目录）。 | 已实现 |
| R14 | 拆条/容器条目的 ROM 相对路径补上**上一级目录前缀**（相对计划根），保证源文件可定位；`roms_raw` 同步拼接。 | 已实现 |
| R15 | 多碟合并：同一平台、同一目录下**仅碟号不同**（`disc/disk/cd/side` + 数字）的单文件条目合并为一条多碟条目，游戏名取去碟号的主名；媒体与补丁随合并迁移。 | 已实现 |
| R16 | 游戏目录名：`<platform>/<sanitize(条目名)>`；目标已存在时置 `target_exists`。 | 已实现 |

---

## 3. 平台判定（优先级从高到低）

| 编号 | 规则 | 状态 |
| --- | --- | --- |
| R17 | ① 条目 `source_subdir` 的目录名命中平台别名 → 用该平台，但需 `roms_fit_platform` 用扩展名复核。 | 已实现 |
| R18 | ② 拖入的根目录名命中平台（如直接拖 `psp/`，`plan->root_platform`）→ 顶层文件按该平台，同样用扩展名复核。 | 已实现 |
| R19 | ③ 扩展名候选唯一 → 用该平台。 | 已实现 |
| R20 | ④ 压缩包：内容分类给出的 `ac->platform` 作为 fallback（此时清除 `ambiguous`，不再问用户）。 | 已实现 |
| R21 | ⑤ 仍无法确定 → `ambiguous = TRUE`，GUI 弹「指定平台」框。候选顺序：**压缩包内容候选**（`ac->candidates`，即包内 ROM 命中过的平台）→ 该后缀所属平台（非压缩包）→ 全部平台（仅兜底）；定完后 `rh_import_entry_assign_platform` 重建 `game_dir` 并重算 `target_exists`。绝不能因为外层是 `.zip` 就直接列全部平台。 | 已实现 |
| R22 | 目录名与文件扩展名不符（如 `psp/` 里放了 `.nes`）→ 不强行按目录名，置 `ambiguous` 交用户指定。 | 已实现 |
| R23 | 指定平台框的显示内容：**条目名 + 换行 + 带扩展名的文件名**（多文件时先组名 + `[平台]`，再缩进列文件，最多 8 个，超出显示 `…`）。 | 已实现 |

---

## 4. 压缩包分流与「判不出」

`rh_classify_archive` 对包内条目统计后给出分支：

| 分支 | 判定条件 | 处理 |
| --- | --- | --- |
| `PSV` | 含 `sce_sys/` 或 `pcs*` 组件 | 单文件条目，平台由内容/用户定 |
| `PATCHES` | ROM=0 且 补丁>0 | `is_patch_bundle`：整包作为补丁包，**必须归属已有游戏**，执行时进该游戏 `patcher/` |
| `ARCADE` | 街机成员 ≥ 2 | 一个包 = 一个游戏（`is_arcade`） |
| `AMBIGUOUS` | 多平台 / 含二义后缀 | 记为待选条目（`ambiguous`），计入 `skipped_ambiguous_archives` |
| `SINGLE_ROM` | 恰好 1 个 ROM，无补丁/媒体（包内的未知杂项如 `.nfo/.sfv` 忽略） | 平台取内容平台，直接可用 |
| `MIXED` | 其余（ROM+媒体；成员后缀全部无法识别的包，如 MAME/Model 3 的 `.29`/`.ic1`） | 视为单文件条目并标记待定，计入 `skipped_mixed_archives`。**内容判不出时不得替用户假设成街机包**，交「指定平台」框由用户决定 |

**压缩包分支的两条硬约束（实机验收得出）：**

1. **不得因外层 `.zip` 后缀就弹平台框**：候选必须来自包内条目；只有包内条目
   在 `platforms.conf` 里完全匹配不到平台时，才退回「全部平台」。
2. **单 ROM 包不能被未知杂项拖成混装**：包内 `1 个 ROM + readme.nfo` 仍是
   `SINGLE_ROM`；只有真出现补丁或媒体成员才算 `MIXED`。

**R24**：压缩包 `rh_archive_list` 失败（损坏、不支持的容器）→ 按普通文件保留，
不丢数据，格式按外层容器记录。

**R25：什么叫「压缩包判不出、候选列表可能为空」？**

指压缩包**能列出条目**，但仍无法得到唯一平台，因而「指定平台」框里的候选为 0：

1. 包内条目扩展名在 `platforms.conf` 中匹配不到任何平台（如包内是 `.dat`、
   `.bin` 之外的杂项），`platform_ids` 为空，`ac->platform == NULL`；
2. 包内 ROM 扩展名本身是**二义后缀**（如 `.bin` 同时属于多个平台），
   `rh_classify_file(...)->ambiguous` 为真，因此不走 `SINGLE_ROM`；
3. 包内混装（`MIXED`）或多平台（`AMBIGUOUS`），本来就不该自动定平台；
4. `rh_archive_list` 直接失败（损坏/不支持的容器）——此时连压缩包内容都不知道。

上述任一情况，条目的 `candidates` 为空，GUI 只能给出「无法判定，请手动指定」
或让用户按 R9 决定它是游戏还是补丁。

---

## 5. 单独出现的补丁 / 媒体 / `.pkg`（R9，已实现）

起点：顶层出现 `.pkg`、`.ips/.bps/.xdelta` 等补丁、或 `.png/.mp4` 等媒体。
判定条件：扫描到的独立文件，其扩展名出现在任一平台的 `patch_formats` 里，
或本身被分类为补丁/媒体，即置 `needs_attach_decision`，计入
`plan->pending_attachments`。这类文件既可能是「本体」（游戏 ROM），也可能是
「附属物」，**不能一律当补丁，也不能一律当游戏**。

### 5.1 交互

1. 对每个这类文件弹框，标题带文件名，两个选项：
   - **这是游戏本体** → 走既有流程（进入 §2/§3，平台判定后照常导入）。
   - **这是补丁 / 媒体** → 进入 5.2。
2. 选「补丁/媒体」后先选类型：`补丁（patcher/）` 或某个媒体类型
   （covers / screenshots / videos / marquees / miximages / intro）。
3. 再确定**归属游戏**：
   - 库内已有该游戏 → 用户直接选择（列表可搜索，按文件名相似度降序，
     展示「游戏名 [平台] — 目录 (相似度%)」）。
   - 库内没有该游戏 → 允许**空 ROM 创建游戏条目**：
     - 名称输入框默认填充 = **该文件名去扩展名**；
     - 平台必选（全部平台可选）；
     - 生成的条目 `roms` 为空，媒体/补丁照常写入；
     - 目标目录若已存在同目录游戏，执行时并入该游戏，不再新建一行；
     - ROM 之后可在详情页「Install / Replace」补入。
4. 落点（`entry->attach_target`，相对游戏目录）：
   - 补丁 → `patcher/<文件名>`；
   - 媒体 → `<类型目录>/<主 ROM 主干><媒体扩展名>`（目录名以 `platforms.yml/conf`
     的 `[media_type_dirs]` 为准）。**基准是游戏主 ROM 的文件名主干，不是
     游戏名、也不是源文件名**：前端按 ROM 名找媒体，而 ROM 文件名与游戏名
     常常不同。多碟取去碟号主名，空 ROM 条目才回落游戏名。
5. 交互框取消 = 只跳过这一个文件（条目保持未判定，执行阶段记为跳过），
   后续待判定文件继续询问。
6. 附件条目不参与 ROM 查重对话框，但会做**附件内容查重**：
   对目标游戏下同 kind 的附件比较大小 + SHA1，完全相同的标记
   `attach_duplicate`，执行时整条跳过（避免同一附件导入两份）。
   确认框单列「重复附件已忽略 N」。
7. 附件参与目标位置的冲突检测；冲突处置沿用确认框的三个选项。

### 5.2 媒体类型判定（N3）

- 文件位于已知媒体目录内 → 直接按该目录定类型（`covers/` → covers）。
- 否则按 `[media_suffix_rules]` 给出**建议类型**，并让用户确认/改选
  （`.png` 同时可作 covers / screenshots / marquees / miximages）。

### 5.3 空 ROM 新条目（N2）

- 空 ROM 条目**计入**待导入数量，同时在确认框中单列：
  「新建游戏 N」「随附附件 M」「纯补丁包 P」「空 ROM 条目 K」。
  随附到已有游戏的补丁/媒体**不算**新建游戏（实机验收发现的计数错误）。
- 执行阶段：只为该条目建目录、写媒体/补丁、写 `games` 记录，不写 `roms`。
- 后续补 ROM 走详情页「Install / Replace」，等同一次单文件导入。

### 5.4 核心接口

| 接口 | 作用 |
| --- | --- |
| `rh_import_entry_set_game` | 判定为游戏本体，清除待判定标记 |
| `rh_import_entry_set_attachment` | 判定为补丁/媒体，计算 `attach_target` 并清空平台与归属 |
| `rh_import_entry_assign_attachment_game` | 归属到已有游戏（`target_game_id` + 游戏目录） |
| `rh_import_entry_assign_new_game` | 空 ROM 新条目：名字 + 平台 → 重建 `game_dir`，并按该目录已有游戏（或名字）重算媒体落点 |

---

## 6. 查重与冲突

| 编号 | 规则 | 状态 |
| --- | --- | --- |
| R26 | 查重键：`size` + `sha1` / `canon_sha1`（按容器头规则去掉头部的规范化 SHA1）。命中后记录：已有游戏名、已有相对路径、是否同名、相似度。 | 已实现 |
| R27 | 相似度 = 对**归一化文件名主干**做编辑距离，按较长者归一为 0–100（两边都空为 100，一边空为 0）。用于展示排序与「全部设为」的参考，不直接决定动作。 | 已实现 |
| R28 | 重复处置动作：**忽略**（默认）/ 共存（改名 `stem (2).ext`）/ 覆盖（旧文件先移入库内回收库）。可按条目单独设置，也可「全部设为」。 | 已实现 |
| R29 | 目标位置已有同名 ROM / 补丁 → `collisions`，确认框统一选择：**跳过**（默认）/ 覆盖 / 共存。**媒体不弹冲突框**（媒体没有 DAT 名）：同名不同内容一律自动改名共存为 `stem-1.ext`。 | 已实现 |
| R30 | 共存编号规则：`stem (2).ext`、`stem (3).ext` 递增；多碟 m3u 同样按 `(2).m3u` 分份，不覆盖已有 m3u。附件里的**媒体**例外，用 `stem-1.ext`、`stem-2.ext`：媒体名要与 ROM 名对得上，括号编号会被前端当成另一个 ROM 名。 | 已实现 |

---

## 7. 执行阶段

1. 逐条目处理：先复制到同目录临时名 `<目标>.romham-part`，成功后原子改名为最终名。
2. 单事务内写 `games` / `roms` / `media`（含 patcher 补丁）与 `job_items` 状态。
3. 复制过程中顺带算 CRC32 与 SHA1；`name_mode = DAT` 且唯一命中 DAT 时改用标准 ROM 名。
4. 多碟条目生成 `<游戏名>.m3u`（`options.generate_m3u`，GUI 固定开启）；m3u 内容按碟号排序，写相对路径。
5. 任一步失败：回滚事务、删除本次复制的文件与本次创建的空目录，记 `failed`，继续后续条目。
6. 取消只发生在**条目边界**：已提交条目保留，当前条目回滚，返回 `RH_ERR_CANCELLED`。
7. 落盘文件名只用 basename（路径前缀仅供来源定位），避免把相对路径当文件名写进库。

---

## 8. 确认框展示

- 单文件条目：`条目名` + 一行带后缀的文件名。
- 多文件条目：先 `组名 [平台]`，再缩进逐行列文件名（最多 8 个，超出 `…`）。
- 详情展开/收起时，**宽度保持不变**（宽度一变，长行重新换行，看起来像文字在跳）；
  高度按文本内容计算，下限一行、上限 360px，超出部分用滚动条；按钮行位置固定不动，
  收起后尺寸复原。
- 重复项：「全部设为」的三个选项名与「处置」列保持一致（忽略 / 共存 / 覆盖）。

---

## 9. 统计口径

| 字段 | 含义 |
| --- | --- |
| `files_scanned` | 已识别的有效文件数（ROM/归档/补丁/媒体） |
| `skipped_unknown` | 扩展名无法识别的文件数 |
| `pending_attachments` | 待用户判定「游戏 or 补丁/媒体」的条目数（R9） |
| `skipped_patch_archives` | 纯补丁包数 |
| `skipped_mixed_archives` | 混装包数（规划阶段的计数，含后缀全无法识别、等用户指定的包；确认框不再展示该数字，只展示仍未指定平台的条目） |
| `skipped_ambiguous_archives` | 二义包数 |
| `guessed_names` / `escaped_names` | GB18030 推测成功 / 只能转义的名字数 |

执行统计：`imported` / `skipped` / `failed` / `renamed` / `dup_ignored` /
`dup_coexisted` / `dup_overwritten` / `cancelled`。

---

## 10. 与代码的对应

| 规则 | 位置 |
| --- | --- |
| R3、R4、R10–R14 | `scan_game_tree` / `scan_platform_container` / `dir_is_platform_container` |
| R6、R7 | `rh_classify_file`（`src/core/classify.c`） |
| R8 | `media_dir_kind` + `consume_file` |
| R9 | `plan_add_file`（标记）+ `rh_import_entry_set_*` / `execute_attachment` + GUI `askAttachmentDecision` |
| R15 | `disc_base_name` / `merge_disc_entries` |
| R17–R21 | `resolve_platform` / `add_single_entry` / `rh_import_entry_assign_platform` |
| R24–R25 | `plan_add_file` + `rh_classify_archive` |
| R26–R28 | `rh_import_plan_detect_duplicates_full` / `rh_import_dup_set_action` |
| R29–R30 | `rh_import_plan_detect_collisions` / `coexist_name` / m3u 分份 |
| R5 落盘定位 | `native_from_raw` / `source_path` / `rh_fname_*` |
