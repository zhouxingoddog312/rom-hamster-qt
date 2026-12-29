/*
 * store.h —— 唯一持有 SQL 的模块（ARCHITECTURE.md §4、§5.1）
 */
#ifndef RH_STORE_H
#define RH_STORE_H

#include <glib.h>

#include "rh-err.h"
#include "rh-records.h"

typedef struct RhStore RhStore;

/*
 * 检索条件：字符串为 NULL 表示不限（§3、§4）。
 *
 * 13 个筛选维度：platform / genre / developer / publisher / region /
 * patch_type / year_from / year_to / multi / has_patch / rom_status /
 * rom_format / tag（外加 search 关键字，走 LIKE；FTS5 不可用时行为一致）。
 */
typedef struct {
    const char *platform;   /* 规范平台 ID */
    const char *search;     /* 子串匹配 name / game_main_name（大小写不敏感） */
    const char *tag;        /* 单个标签名 */
    const char **tags;      /* 多个标签名，n_tags > 0 时优先于 tag */
    int         n_tags;
    const char *rom_status; /* good/baddump/unknown */
    const char *order_by;   /* "name"（默认）/"year"/"rating"/"updated"/"discs" */
    gboolean descending;
    int limit;              /* <=0 时取 200；-1 表示不限（导出用） */
    int offset;

    /* M3 新增维度 */
    const char *genre;
    const char *developer;
    const char *publisher;
    const char *region;
    const char *patch_type;
    int year_from;          /* 0 = 不限 */
    int year_to;            /* 0 = 不限 */
    int multi;              /* 0 不限 / 1 是 / 2 否（零初始化即不限） */
    int has_patch;          /* 0 不限 / 1 是 / 2 否 */
    const char *rom_format; /* raw/zip/7z/chd/cso/wbfs */
} RhGameFilter;

/*
 * 打开（必要时创建）库文件。
 * path 必须是 UTF-8（Windows 下由 rh_path_utf8_from_native 转换 argv 得到），
 * 因为 sqlite3_open_v2 的路径参数要求 UTF-8。
 * - schema 为空：建 v1 并写入 user_version；
 * - user_version 低于程序：按迁移表升级；
 * - user_version 高于程序：**只读**打开（store_is_read_only() 为 TRUE），
 *   前端据此拒绝写入并提示升级程序（§3.4、§9.4）。
 */
RhStore *store_open(const char *path, RhErr *out_err);
void store_close(RhStore *store);

int store_schema_version(const RhStore *store);
gboolean store_is_read_only(const RhStore *store);
gboolean store_in_transaction(const RhStore *store);

/* ---------------------------------------------------------------------------
 * 事务：一条记录一个事务（§3.5）。已处于事务中时不会再嵌套开启。
 * ------------------------------------------------------------------------- */
RhErr store_begin(RhStore *store);
RhErr store_commit(RhStore *store);
RhErr store_rollback(RhStore *store);

/* ---------------------------------------------------------------------------
 * 游戏记录。store_game_insert 会同时写 roms / media / tags，
 * 并保证 same transaction；失败时整条记录不落库。
 * ------------------------------------------------------------------------- */
RhErr store_game_insert(RhStore *store, const RhGame *game,
                        const GPtrArray *roms,   /* RhRomFile*，可为 NULL */
                        const GPtrArray *media,  /* RhMediaFile*，可为 NULL */
                        const GPtrArray *tags);  /* gchar*，可为 NULL */

RhErr store_game_update(RhStore *store, const RhGame *game);
/* 追加 ROM/媒体到已有游戏（同目录重复导入时合并）；不替换已有行。 */
RhErr store_game_append_roms(RhStore *store, const char *game_id,
                             const GPtrArray *roms,  /* RhRomFile*，可为 NULL */
                             const GPtrArray *media);/* RhMediaFile*，可为 NULL */
/* 追加媒体并更新游戏元数据；两件事在同一事务中完成。 */
RhErr store_game_append_media(RhStore *store, const RhGame *game,
                              const GPtrArray *media);
RhErr store_game_delete(RhStore *store, const char *id);
/* 删除单个 ROM/媒体行（kind 为 NULL 表示 ROM），空游戏一并清理。 */
RhErr store_delete_file_row(RhStore *store, const char *dir_path,
                            const char *filename, const char *kind);
/* 只删文件行，不清理空游戏（导入覆盖时先删旧行再插入新行）。 */
RhErr store_delete_file_row_keep_game(RhStore *store, const char *game_id,
                                      const char *filename, const char *kind);
/* 重命名单个 ROM/媒体行；重名返回 RH_ERR_EXISTS，原行不存在返回 RH_ERR_NOT_FOUND。 */
RhErr store_rename_file_row(RhStore *store, const char *game_id,
                            const char *kind, const char *old_name,
                            const char *new_name);
/* 替换 ROM 内容后回写大小与三种哈希，并清空 canon_sha1（待 dedup 重算）。 */
RhErr store_rom_replace_hashes(RhStore *store, const char *game_id,
                               const char *filename, gint64 size,
                               const char *crc32, const char *md5,
                               const char *sha1);
gboolean store_game_id_exists(RhStore *store, const char *id, RhErr *out_err);
/* 游戏是否还有任何 ROM/媒体行（删除单个文件后判断是否该整体清理）。 */
gboolean store_game_has_files(RhStore *store, const char *game_id);
/* ROM + 媒体行数；删除单个文件前判断是不是最后一个。 */
int store_game_file_count(RhStore *store, const char *game_id);

/* ---------------------------------------------------------------------------
 * 库内回收库（schema v7）。文件搬移由 trash.c 负责，这里只做记录与快照。
 * 快照必须在删除原行之前调用；还原时按快照重建记录。
 * ------------------------------------------------------------------------- */
typedef struct {
    gchar *id;
    gchar *kind;        /* "game" / "file" */
    gchar *game_id;
    gchar *game_name;
    gchar *platform;
    gchar *dir_path;    /* 相对库根的游戏目录 */
    gchar *filename;    /* file：游戏目录内的相对文件名；game 为 NULL */
    gchar *media_kind;  /* file 且为媒体时是媒体类型；ROM 为 NULL */
    gchar *trash_rel;   /* 相对库根，如 ".trash/<id>/name"；无文件时为空串 */
    gchar *deleted_at;
    gint64 size;
    gboolean has_game_snapshot;
} RhTrashItem;

void rh_trash_item_free(RhTrashItem *item);
void rh_trash_item_free_func(gpointer data);

GPtrArray *store_trash_list(RhStore *store, RhErr *out_err); /* RhTrashItem* */
/* 查询单条；不存在时返回 RH_OK 且 *out = NULL。 */
RhErr store_trash_get(RhStore *store, const char *id, RhTrashItem **out);

RhErr store_trash_meta_insert(RhStore *store, const RhTrashItem *item);
RhErr store_trash_snapshot_game(RhStore *store, const char *trash_id,
                                const char *game_id);
RhErr store_trash_snapshot_rom(RhStore *store, const char *trash_id,
                               const char *game_id, const char *filename);
RhErr store_trash_snapshot_media(RhStore *store, const char *trash_id,
                                 const char *game_id, const char *kind,
                                 const char *filename);
RhErr store_trash_snapshot_tags(RhStore *store, const char *trash_id,
                                const char *game_id);
/* 游戏记录 + 全部 ROM/媒体/标签的总字节数（用于回收库列表）。 */
RhErr store_game_total_size(RhStore *store, const char *game_id, gint64 *out);

/* 按快照重建记录；rom_name_override/media_name_override 非 NULL 时替换
 * 快照里的文件名（同名冲突时还原成 "name (2).ext"）。 */
RhErr store_trash_restore_rows(RhStore *store, const char *trash_id,
                               const char *game_id,
                               const char *rom_name_override,
                               const char *media_name_override);
/* 孤立文件条目还原前，若游戏记录已不存在则补一条最小记录。 */
RhErr store_trash_ensure_game(RhStore *store, const char *game_id,
                              const char *platform, const char *name,
                              const char *dir_path);
RhErr store_trash_delete_rows(RhStore *store, const char *id);

RhGame    *store_game_get(RhStore *store, const char *id, RhErr *out_err);
/* 按目录查找游戏；重复导入同一目录时用于合并。 */
RhGame    *store_game_get_by_dir(RhStore *store, const char *dir_path,
                                 RhErr *out_err);
GPtrArray *store_roms_for_game(RhStore *store, const char *id, RhErr *out_err);
/* 只改一个 ROM 的碟号（manage 重排碟片用）；disc_no <= 0 写 NULL。 */
RhErr store_rom_set_disc(RhStore *store, const char *game_id,
                         const char *filename, int disc_no);
GPtrArray *store_media_for_game(RhStore *store, const char *id, const char *kind,
                                RhErr *out_err); /* kind 为 NULL 时返回全部 */
GPtrArray *store_tags_for_game(RhStore *store, const char *id, RhErr *out_err);

GPtrArray *store_games_list(RhStore *store, const RhGameFilter *filter, RhErr *out_err);
gint64     store_games_count(RhStore *store, const RhGameFilter *filter, RhErr *out_err);

/* ---------------------------------------------------------------------------
 * 重复文件识别（§5.1：SQL 留在 store，文件相关的判断留给 dedup）
 * ------------------------------------------------------------------------- */

/* 返回 GPtrArray<RhDupGroup*>，调用方 g_ptr_array_unref。
 * platform 为 NULL 表示不限；只返回成员数 > 1 的簇。 */
GPtrArray *store_roms_dup_groups(RhStore *store, const char *platform,
                                 RhErr *out_err);
GPtrArray *store_media_dup_groups(RhStore *store, const char *platform,
                                  RhErr *out_err);

/* 待补算摘要的条目，返回 GPtrArray<RhDupMember*>。 */
GPtrArray *store_roms_missing_hash(RhStore *store, const char *platform,
                                   RhErr *out_err);
GPtrArray *store_media_missing_hash(RhStore *store, const char *platform,
                                    RhErr *out_err);

/* 导入查重候选：同平台、sha1 或 canon_sha1 命中的 ROM。
 * 返回 GPtrArray<RhDupMember*>。 */
GPtrArray *store_roms_by_hash(RhStore *store, const char *platform,
                              const char *hash, RhErr *out_err);

/* 回写摘要。crc32/canon_sha1/canon_crc32 可为 NULL（沿用旧值）；size < 0 表示
 * 不改 size，canon_size <= 0 表示不改内容大小。目标行不存在返回 RH_ERR_NOT_FOUND。 */
RhErr store_rom_set_hashes(RhStore *store, const char *game_id,
                           const char *filename, gint64 size,
                           const char *crc32, const char *sha1,
                           const char *canon_sha1, const char *canon_crc32,
                           gint64 canon_size);
RhErr store_media_set_hash(RhStore *store, const char *game_id,
                           const char *kind, const char *filename, gint64 size,
                           const char *crc32, const char *sha1);

/* ---------------------------------------------------------------------------
 * 库统计（只读，SQL 留在 store.c；manage/stats 命令使用）
 * ------------------------------------------------------------------------- */
typedef struct {
    gint64 games;
    gint64 roms;
    gint64 media;
    gint64 rom_bytes;
    gint64 media_bytes;
    gint64 multi_disc;   /* is_multi_disc = 1 的游戏数 */
    gint64 arcade;
    gint64 with_patch;   /* patch_type != '' */
    gint64 dat_matched;  /* dat_source 非空的游戏数 */
    gint64 missing_rom;  /* 没有任何 ROM 记录的游戏数 */
} RhLibStats;

typedef struct {
    gchar *platform;
    gint64 games;
    gint64 roms;
    gint64 rom_bytes;
} RhPlatformStats;

void rh_platform_stats_free(RhPlatformStats *stats);

RhErr      store_stats(RhStore *store, RhLibStats *out, RhErr *out_err);
GPtrArray *store_stats_by_platform(RhStore *store, RhErr *out_err); /* RhPlatformStats* */

/* ---------------------------------------------------------------------------
 * 作业（导入/导出进度持久化，§5 job 模块）
 * ------------------------------------------------------------------------- */
RhErr store_job_create(RhStore *store, const char *kind, int total, gint64 *out_id);
RhErr store_job_progress(RhStore *store, gint64 job_id, int done);
RhErr store_job_finish(RhStore *store, gint64 job_id, const char *error);
RhErr store_job_set_state(RhStore *store, gint64 job_id, const char *state);

typedef struct {
    gint64 id;
    gchar *kind;
    gchar *state;
    gint   total;
    gint   done;
    gchar *created_at;
} RhJobInfo;

void rh_job_info_free(RhJobInfo *info);
/* state 不是 done/failed 的作业，按 id 升序；调用方 g_ptr_array_unref。 */
GPtrArray *store_job_list_unfinished(RhStore *store, RhErr *out_err);
/* 写入/更新一个作业条目；导入执行阶段把状态与游戏记录放在同一事务里。 */
RhErr store_job_item_set(RhStore *store, gint64 job_id, int seq,
                         const char *src, const char *action,
                         const char *platform, const char *target_id,
                         const char *state, const char *message);
/* 按来源标签查最近一条条目状态；未找到 *out_state = NULL。 */
RhErr store_job_item_state(RhStore *store, gint64 job_id, const char *src,
                           const char *platform, gchar **out_state);
/* 按 (seq, 来源标签) 查条目状态（续做用）。标签可能重复（同一新游戏的多个
 * 附件都叫游戏名），seq 也可能因计划变化对不上同一个文件，两者都相同才算
 * 是同一条目。 */
RhErr store_job_item_state_seq(RhStore *store, gint64 job_id, int seq,
                               const char *src, gchar **out_state);

typedef struct {
    int    seq;
    gchar *src;
    gchar *state;   /* imported / skipped / failed */
    gchar *message; /* 跳过或失败原因，可能为 NULL */
} RhJobItem;
void rh_job_item_free(RhJobItem *item);
/* 列出某个作业的全部条目结果，按 seq 升序；调用方 g_ptr_array_unref。
 * 导入结束时用它在结果框里逐条说明“成功/跳过/失败及原因”。 */
GPtrArray *store_job_items_list(RhStore *store, gint64 job_id, RhErr *out_err);

/* ---------------------------------------------------------------------------
 * DAT：XML 解析归 dat.c，这里只落库与按哈希查（§5.1 边界表）。
 * store_dat_begin 对同一 (platform, path) 是"替换"语义：旧索引先清空，
 * dats.id 保持不变，已有 roms.dat_id 仍然有效。
 * store_dat_abort 删除整条 DAT，并把引用它的 roms.dat_id 置 NULL。
 * ------------------------------------------------------------------------- */
RhErr store_dat_begin(RhStore *store, const char *platform, const char *path,
                      const char *name, const char *version,
                      const char *encoding, gint64 *out_id);
RhErr store_dat_entries_add(RhStore *store, gint64 dat_id,
                            const GPtrArray *entries); /* RhDatEntry* */
RhErr store_dat_finish(RhStore *store, gint64 dat_id, const char *name,
                       const char *version, const char *file_sha1,
                       gint64 skipped, gint64 *out_count);
RhErr store_dat_abort(RhStore *store, gint64 dat_id);
RhErr store_dat_count(RhStore *store, gint64 *out);

/* 一条已导入 DAT 的元数据（dat list 使用）。字符串均由本结构持有。 */
typedef struct {
    gint64 id;
    gchar *platform;
    gchar *path;
    gchar *name;
    gchar *version;
    gchar *encoding;
    gchar *imported_at;
    gint64 entry_count;
    gint64 skipped;
    gchar *file_sha1;
} RhDatInfo;

void rh_dat_info_free(RhDatInfo *info);

/* 按 platform、name、path 升序列出全部已导入 DAT。
 * 返回 GPtrArray<RhDatInfo*>（调用方 g_ptr_array_unref）；
 * 空库返回空数组且 *out_err = RH_OK。 */
GPtrArray *store_dat_list(RhStore *store, RhErr *out_err);

/* 查 (platform, path) 已导入的 DAT 元数据，用于"内容未变则跳过重建"。
 * 不存在返回 RH_OK，三个出参保持 NULL/0。 */
RhErr store_dat_lookup(RhStore *store, const char *platform, const char *path,
                       gchar **out_file_sha1, gint64 *out_id,
                       gint64 *out_entry_count);

/* algo 只接受 crc32 / md5 / sha1；platform 为 NULL 表示不限。
 * size > 0 时额外要求 size 吻合（size 为 NULL 的条目不受限制）；
 * size = 0 不加条件。
 * 返回 GPtrArray<RhDatMatch*>，调用方用 g_ptr_array_unref 释放。 */
RhErr store_dat_find_by_hash(RhStore *store, const char *algo, const char *hash,
                             gint64 size, const char *platform, GPtrArray **out);

/* 按该平台已导入的 DAT 重算 games.rom_status（good / baddump / unknown）。
 * 该平台一个 DAT 都没有时什么都不做，避免把已有结论清成 unknown。
 * out_updated 返回结论发生变化的游戏数，可为 NULL。 */
RhErr store_games_reapply_dat_status(RhStore *store, const char *platform,
                                     guint *out_updated);

#endif /* RH_STORE_H */
