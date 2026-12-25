/*
 * import.h —— 导入预扫描（ARCHITECTURE.md §5、§6.2）
 *
 * 只读阶段：遍历来源目录、分类文件、给出计划，不创建目录、不复制、不改库。
 * 所有写操作属于执行阶段（后续实现）。
 *
 * 每个名字同时保留「显示名」（UTF-8，可能来自 GB18030 推测或转义）与
 * 「原始字节」：显示名用于 UI/入库，原始字节用于定位磁盘上的真实文件
 * （见 rh-fname.h）。绝不因编码推测重命名来源文件。
 */
#ifndef RH_IMPORT_H
#define RH_IMPORT_H

#include <glib.h>

#include "rh-err.h"
#include "rh-fname.h"
#include "platform.h"
#include "store.h"

typedef struct {
    gchar  *kind;          /* 媒体类型（RhMediaKind） */
    gchar  *filename;      /* 相对所在游戏目录，用 '/' */
    GBytes *filename_raw;  /* 同一路径的原始字节 */
} RhImportMediaFile;

/*
 * 单独出现的文件（顶层补丁、顶层媒体、.pkg 这类二义后缀）既可能是游戏本体，
 * 也可能属于某个已有/新建游戏。导入前由用户判定，再按此决定落盘位置。
 */
typedef enum {
    RH_ATTACH_NONE = 0,   /* 未判定：仍按游戏本体处理 */
    RH_ATTACH_PATCH = 1,  /* 补丁：落 <游戏目录>/patcher/ */
    RH_ATTACH_MEDIA = 2   /* 媒体：落 <游戏目录>/<类型目录>/ */
} RhAttachKind;

/*
 * 导入前查重时用户可选的处置。默认忽略，避免无提示覆盖。
 *
 * 「内容重复」不等于「同一个游戏」：
 *   IGNORE    跳过该 ROM；
 *   SEPARATE  作为独立游戏导入自己的游戏目录，保持源文件名；
 *   MERGE     归入已有游戏目录，保持源文件名，仅同目录确有同名文件时用
 *             " (2)" 后缀共存；
 *   OVERWRITE 覆盖已有重复文件（归入已有游戏的一种，仅库内已有游戏可用）；
 *   FILL      多碟部分重复时补全到已有游戏：只把缺少（未命中）的碟加入
 *             目标已有游戏，已命中的碟不重复添加。
 */
typedef enum {
    RH_DUP_IGNORE = 0,
    RH_DUP_SEPARATE = 1,
    RH_DUP_MERGE = 2,
    RH_DUP_OVERWRITE = 3,
    RH_DUP_FILL = 4
} RhDupAction;

/* job_items.message 的结构化写入映射格式首行：其后每行 "源名\t入库名"，
 * 生成物（如 m3u）源名为空。没有该首行时仍按旧的逗号分隔文件名解析。 */
#define RH_WRITES_MAGIC "#rh-writes1"

/* 多碟条目查重结果的整套分类（方案 A：不允许把同一套碟拆到不同游戏）。 */
typedef enum {
    RH_DUP_SET_NONE = 0,             /* 不是多碟或没有重复项 */
    RH_DUP_SET_ALL_SAME_GAME = 1,    /* 所有碟重复且命中同一个已有游戏 */
    RH_DUP_SET_PARTIAL_SAME_GAME = 2,/* 部分碟重复，重复碟命中同一个已有游戏 */
    RH_DUP_SET_PARTIAL_MULTI_GAME = 3/* 重复碟命中多个不同已有游戏 */
} RhImportDupSetKind;

typedef struct {
    RhImportDupSetKind kind;
    gchar     *game_id;       /* 目标已有游戏 ID；同批次目标可能为 NULL */
    gchar     *game_dir;      /* 目标已有游戏目录（相对库根） */
    gchar     *game_name;     /* 目标已有游戏名 */
    guint      rom_total;     /* 条目 ROM/碟总数 */
    guint      dup_count;     /* 命中重复的 ROM 数 */
    gboolean   has_library_target; /* 全部命中库内已有游戏（可覆盖） */
} RhImportDupSet;

typedef struct {
    guint       rom_index;        /* entry->roms 下标 */
    gchar      *sha1;
    gchar      *existing_game_id; /* 库内已有游戏 ID；同批次重复时为 NULL */
    gchar      *existing_rel_path;/* 库内 "<dir_path>/<filename>" 或本批计划的相对路径 */
    gchar      *existing_filename;/* 已有（或本批前一份）文件名 */
    gchar      *existing_name;    /* 已有（或本批前一份）游戏显示名 */
    gchar      *existing_game_dir;/* 已有（或本批前一份）游戏目录，相对库根 */
    gboolean    from_batch;       /* TRUE：匹配到本批次另一个来源文件 */
    gint64      size;
    gboolean    same_name;
    int         similarity;       /* 0-100 */
    RhDupAction action;
} RhImportDup;

/* 目标目录已有同名文件时的处理方式（用户确认时统一选择）。 */
typedef enum {
    RH_COLLISION_SKIP = 0,      /* 整条跳过（默认，不覆盖任何文件） */
    RH_COLLISION_OVERWRITE = 1, /* 覆盖；旧文件移入库内回收库 */
    RH_COLLISION_COEXIST = 2    /* 新文件改名共存，如 "name (2).nes" */
} RhImportCollisionAction;

typedef struct {
    gchar     *source_subdir;     /* 相对来源根目录；顶层文件为空串 */
    GBytes    *source_subdir_raw; /* source_subdir 的原始字节 */
    gchar     *platform;          /* 规范平台 ID，可 NULL */
    gchar     *name;              /* 推断的显示名 */
    gchar     *game_dir;          /* 计划目录 "<platform>/<name>"，未定平台时 NULL */
    GPtrArray *roms;              /* gchar*，相对 source_subdir */
    GPtrArray *roms_raw;          /* GBytes*，与 roms 一一对应 */
    GPtrArray *media;             /* RhImportMediaFile* */
    GPtrArray *patches;           /* gchar* */
    GPtrArray *patches_raw;       /* GBytes*，与 patches 一一对应 */
    gboolean   ambiguous;         /* 平台无法唯一确定 */
    /* 压缩包内容给出的平台候选（平台 ID，可能为空）：平台未定时 GUI 优先用它，
     * 而不是外层 .zip 后缀。 */
    GPtrArray *platform_candidates;
    gboolean   target_exists;     /* 目标目录已存在（只读探测） */
    gboolean   is_arcade;         /* 街机 ZIP：一个包就是一个游戏 */
    gboolean   is_patch_bundle;   /* 纯补丁包：roms 保存外层包，patches 保存包内补丁 */
    gchar     *target_game_id;    /* 纯补丁包/附件归属的已有游戏 ID，未指定为 NULL */
    gboolean   needs_attach_decision; /* 导入前必须询问“游戏本体 or 补丁/媒体” */
    RhAttachKind attach_kind;     /* 判定为附属物后的类型 */
    gchar     *attach_media_kind; /* attach_kind = MEDIA 时的媒体类型 */
    gchar     *attach_target;     /* 附件落点（相对游戏目录，如 patcher/x.ips）；
                                   * 媒体改成「主 ROM 主干 + 源扩展名」 */
    gboolean   attach_duplicate;  /* 附件内容与目标游戏已有附件重复 */
    gchar     *rom_format;        /* raw/zip/7z；归档条目按外层容器填写 */
    GPtrArray *dups;              /* RhImportDup*，导入前查重结果 */
    GPtrArray *collisions;        /* gchar*：目标位置已存在的文件（相对游戏目录） */
    RhImportCollisionAction collision_action; /* 默认 RH_COLLISION_SKIP */
    /* 多碟条目整套处置（方案 A）；单碟条目仍用 dups 里逐项 action。 */
    RhDupAction dup_set_action;   /* 默认 RH_DUP_IGNORE */
    gboolean   dup_set_skip;      /* 整套跳过（含未重复的碟） */
    gboolean   dup_set_fill;      /* 仅未命中的碟补入 dup_set_target_game_dir */
    gchar     *dup_set_target_game_id;
    gchar     *dup_set_target_game_dir;
    gchar     *dup_set_target_game_name;
} RhImportPlanEntry;

typedef struct {
    GPtrArray *entries;        /* RhImportPlanEntry* */
    gchar     *source_dir;     /* 预扫描来源根目录，查重时定位文件 */
    /* 来源根目录本身的名字命中平台时（如直接拖入 psp/），用于给顶层文件定平台 */
    gchar     *root_platform;
    guint      files_scanned;
    guint      skipped_unknown;
    guint      pending_attachments;   /* 待用户判定“游戏 or 补丁/媒体”的条目数 */
    guint      guessed_names;  /* 按 GB18030 推测成功的名字数 */
    guint      escaped_names;  /* 无法解码、只能转义的名字数 */
    guint      skipped_patch_archives;    /* 纯补丁包：预扫描发现数，同时生成待归属条目 */
    guint      skipped_mixed_archives;    /* 混装包：预扫描发现数，同时生成待选条目 */
    guint      skipped_ambiguous_archives;/* 二义包：预扫描发现数，同时生成待选条目 */
} RhImportPlan;

void rh_import_media_free(RhImportMediaFile *media);
void rh_import_entry_free(RhImportPlanEntry *entry);
RhImportPlan *rh_import_plan_scan(const RhPlatformRules *rules, const char *source_dir,
                                  RhErr *out_err);
/* 查重进度回调：每检查一个文件调用一次，返回 FALSE 表示取消（RH_ERR_CANCELLED）。 */
typedef gboolean (*RhImportDupProgressFn)(guint done, guint total,
                                          const gchar *filename,
                                          gpointer user_data);
/* 只扫描选中的文件（同一目录），用于“导入文件…”。 */
RhImportPlan *rh_import_plan_scan_files(const RhPlatformRules *rules,
                                        const char *source_dir,
                                        const char *const *filenames,
                                        guint count, RhErr *out_err);
/*
 * 预扫描不知道库根目录，target_exists 只能按来源目录探测。
 * 前端在拿到计划后用库根目录调用一次，重算每个条目的 target_exists。
 * 只读探测，不改计划的其他字段。
 */
void rh_import_plan_set_root(RhImportPlan *plan, const char *root);
/*
 * 预扫描交互阶段为单个条目指定平台。重建 game_dir 并按库根目录重算
 * target_exists；成功时清除 ambiguous。参数无效返回 FALSE，原条目不变。
 */
gboolean rh_import_entry_assign_platform(RhImportPlanEntry *entry,
                                         const char *platform,
                                         const char *root);
/* 为纯补丁包指定已有游戏；立即校验目标，执行时还会再次校验。 */
gboolean rh_import_entry_assign_patch_target(RhImportPlanEntry *entry,
                                             RhStore *store,
                                             const char *game_id);
/* 判定为游戏本体：清除待判定标记，照常走平台判定与导入流程。 */
void rh_import_entry_set_game(RhImportPlanEntry *entry);
/*
 * 判定为补丁/媒体：按类型计算落点（patcher/ 或 <类型目录>/），
 * 清空平台与归属，随后必须调用下面两个归属函数之一。
 * kind 为 MEDIA 时 media_kind 必须是合法媒体类型。
 */
gboolean rh_import_entry_set_attachment(RhImportPlanEntry *entry,
                                        const RhPlatformRules *rules,
                                        RhAttachKind kind,
                                        const char *media_kind);
/* 附件归属到已有游戏：设置 target_game_id、平台与游戏目录。 */
gboolean rh_import_entry_assign_attachment_game(RhImportPlanEntry *entry,
                                                RhStore *store,
                                                const char *game_id);
/*
 * 附件新建条目：以 name（为空时沿用文件名主名）与 platform 建 game_dir。
 * 目标目录已存在时执行阶段会并入该游戏，不再新建一行；媒体落点也按该
 * 游戏的主 ROM 名重算（store 为 NULL 时只能按 name 回落）。
 */
gboolean rh_import_entry_assign_new_game(RhImportPlanEntry *entry,
                                         RhStore *store,
                                         const char *name,
                                         const char *platform,
                                         const char *root);
/*
 * 媒体在库内的文件名主干：多碟取去碟号主名，其次第一条 ROM 主干，空 ROM
 * 条目退回游戏名。补入媒体时也用它，保证与导入落盘的名字一致。
 */
gchar *rh_import_media_stem(RhStore *store, const RhGame *game);
/*
 * 导入前查重：对每个 ROM 按 size + canon_sha1/sha1 找库内已有文件。
 * 结果写入 entry->dups，可重复调用（先清空旧结果）。只读，不改计划其他字段。
 */
RhErr rh_import_plan_detect_duplicates(RhImportPlan *plan, RhStore *store,
                                       const char *root,
                                       const RhPlatformRules *rules,
                                       RhErr *out_err);
/* 同上，带进度与取消；progress 为 NULL 时等价于上一个函数。 */
RhErr rh_import_plan_detect_duplicates_full(RhImportPlan *plan, RhStore *store,
                                            const char *root,
                                            const RhPlatformRules *rules,
                                            RhImportDupProgressFn progress,
                                            gpointer user_data,
                                            RhErr *out_err);
/*
 * 多个计划一起查重（同一次导入的多个来源目录）：除库内查重外，还会检查
 * 本批次内部不同来源文件之间的内容重复，避免先各自独立查库漏掉彼此。
 * plans 为 GPtrArray<RhImportPlan*>，不接管所有权。
 */
RhErr rh_import_plans_detect_duplicates_full(GPtrArray *plans, RhStore *store,
                                             const char *root,
                                             const RhPlatformRules *rules,
                                             RhImportDupProgressFn progress,
                                             gpointer user_data,
                                             RhErr *out_err);
/*
 * 探测每个条目的目标位置已有文件（ROM/媒体/补丁），写入 entry->collisions。
 * 供确认框按目录展示冲突并让用户选择覆盖/共存/跳过；执行阶段仍会重新检查。
 * 可重复调用（先清空旧结果）。只读。
 */
void rh_import_plan_detect_collisions(RhImportPlan *plan, const char *root);

/* 设置某个重复项的处置；rom_index 没有重复记录时返回 FALSE。 */
gboolean rh_import_dup_set_action(RhImportPlanEntry *entry, guint rom_index,
                                  RhDupAction action);
/*
 * 多碟条目整套查重分类；不是多碟或没有重复项时返回 FALSE。
 * out 由调用方 rh_import_dup_set_clear() 释放内部字符串（若返回 TRUE）。
 */
gboolean rh_import_entry_dup_set(const RhImportPlanEntry *entry,
                                 RhImportDupSet *out);
void rh_import_dup_set_clear(RhImportDupSet *set);
/*
 * 多碟条目整套处置：动作作用于整个碟集，不允许把一套碟拆到不同游戏。
 * 合法组合：
 *   ALL_SAME_GAME：跳过 / 作为独立游戏 / 归入已有游戏 / 覆盖（仅库内目标）
 *   PARTIAL_SAME_GAME：跳过 / 作为独立游戏 / 补全到已有游戏
 *   PARTIAL_MULTI_GAME：跳过 / 作为独立游戏
 * 返回 FALSE 表示该条目不是多碟重复集或动作不适用。
 */
gboolean rh_import_entry_set_dup_action(RhImportPlanEntry *entry,
                                        RhDupAction action);
void rh_import_plan_free(RhImportPlan *plan);

/* ---------------------------------------------------------------------------
 * 执行阶段（ARCHITECTURE.md §6.2）：零交互，复制 + 原子改名 + 单条事务。
 * ------------------------------------------------------------------------- */

typedef struct {
    guint    imported;
    guint    skipped;      /* 平台未定、目标已存在等，不写库 */
    guint    failed;       /* 复制或写库失败，已回滚 */
    guint    renamed;      /* 因 DAT 标准名而改名的 ROM 数 */
    guint    dup_ignored;  /* 因重复被忽略的 ROM 数 */
    guint    dup_coexisted;/* 因同目录同名而改名共存的数量 */
    guint    dup_overwritten;/* 覆盖已有文件的数量 */
    guint    dup_merged;   /* 归入已有游戏（无需改名）的数量 */
    gboolean cancelled;
} RhImportExecStats;

/* 导入时的文件名策略。DAT 模式只对唯一命中的 ROM 生效。 */
typedef enum {
    RH_IMPORT_NAMES_ORIGINAL = 0, /* 保留来源文件名（默认） */
    RH_IMPORT_NAMES_DAT = 1       /* 命中 DAT 时改用标准 ROM 名 */
} RhImportNameMode;

typedef gboolean (*RhImportCancelFn)(gpointer user_data);
typedef void (*RhImportExecProgressFn)(guint done, guint total,
                                       const gchar *name, gpointer user_data);

typedef struct {
    const gchar *root;        /* 库根目录，UTF-8 */
    const gchar *source_dir;  /* 预扫描时的来源根目录，UTF-8 */
    gboolean     match_dat;   /* TRUE：复制时算 CRC32 并查已导入的 DAT */
    gboolean     generate_m3u;/* TRUE：多碟游戏生成 <游戏名>.m3u */
    RhImportNameMode name_mode; /* DAT 命中后是否改用标准名 */
    gint64       job_id;      /* >0：条目状态与游戏记录同事务写 job_items */
    RhImportCancelFn cancel;  /* 每个条目开始时检查，返回 TRUE 取消 */
    gpointer     cancel_data;
    RhImportExecProgressFn progress; /* 每处理完一个条目调用 */
    gpointer     user_data;
} RhImportExecOptions;

/*
 * 逐条执行计划。每个条目：
 *   1. 复制到目标目录的临时名，成功后原子改名为最终名；
 *   2. 单个事务内写 games/roms/media（含 patch）与 job_items 状态；
 *   3. 任一步失败：回滚事务、删除本次复制的文件与空目录，记为 failed，
 *      继续处理后续条目（不整体中止）。
 *
 * 取消只发生在条目边界：已提交的条目保留，当前条目回滚，返回
 * RH_ERR_CANCELLED 且 stats.cancelled 为 TRUE。
 */
RhErr rh_import_execute(RhStore *store, const RhPlatformRules *rules,
                        const RhImportPlan *plan,
                        const RhImportExecOptions *options,
                        RhImportExecStats *out_stats);

#endif /* RH_IMPORT_H */
