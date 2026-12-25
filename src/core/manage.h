/*
 * manage.h —— 编辑 / 删除 / 碟片 / 补丁 / 统计 / 完整性（ARCHITECTURE.md §5、§5.1）
 *
 * 不做检索展示：查询由 query/detail 负责。
 */
#ifndef RH_MANAGE_H
#define RH_MANAGE_H

#include <glib.h>

#include "rh-err.h"
#include "rh-records.h"
#include "store.h"

/* 更新一条游戏记录（字段由调用方先 get 再改）。id 不存在返回 RH_ERR_NOT_FOUND。 */
RhErr rh_manage_update(RhStore *store, const RhGame *game);

/*
 * 删除一条游戏记录。
 * library_root 非 NULL 且 delete_files 为 TRUE 时，同时删除
 * <root>/<dir_path> 整个目录；目录必须位于 root 之内（拒绝 ".." 与绝对路径）。
 */
RhErr rh_manage_delete(RhStore *store, const char *id,
                       const char *library_root, gboolean delete_files);

/* ---------------------------------------------------------------------------
 * 单文件管理：定向补入 / 替换 / 重命名。
 * kind 为 NULL 表示 ROM，否则为媒体类型（covers/screenshots/...）。
 * filename 是相对游戏目录的记录名（媒体含 "covers/" 等前缀）。
 * ------------------------------------------------------------------------- */
typedef struct {
    gchar   *target_path;   /* 落盘后的绝对路径 */
    gint64   size;          /* 新文件大小 */
    gboolean replaced;      /* 目标位置原有文件被替换 */
    gboolean hash_changed;  /* 新文件 SHA1 与原记录不同（允许，但提示） */
} RhManageFileResult;

/* 清理调用方分配的结果结构体（只释放内部字符串）。 */
void rh_manage_file_result_clear(RhManageFileResult *result);

/* 按库内 ROM 记录重写游戏目录里已有的 m3u（删除/补入碟后调用）。 */
void rh_manage_refresh_playlists(RhStore *store, const char *library_root,
                                 const char *game_id);

/*
 * 把 source_path 的内容写入指定记录对应的位置，并回写大小与哈希。
 * 只校验源文件是普通文件且扩展名与记录一致（类型检查），不重新扫描库。
 * 目标已存在且 replace 为 FALSE 时返回 RH_ERR_EXISTS；
 * 调用方若希望旧文件进回收站，应在调用前自行移走。
 */
RhErr rh_manage_install_file(RhStore *store, const char *library_root,
                             const char *game_id, const char *kind,
                             const char *filename, const char *source_path,
                             gboolean replace, RhManageFileResult *out);

/*
 * 追加一个新文件记录：用于该分页原本没有这个文件时（未选中任何行点“补入”）。
 * 命名沿用导入逻辑：源文件名做非法字符清洗；ROM 唯一命中 DAT 时改用 DAT 标准名；
 * 媒体改名为「主 ROM 主干 + 源扩展名」，补丁保留源文件名；与已有记录或磁盘文件
 * 重名时 ROM 按 “ (2)”“ (3)”、媒体按 “-1”“-2” 编号共存，不覆盖。媒体记录名带
 * "<kind>/" 前缀。ROM 追加成功且游戏目录已有 m3u 时按磁盘顺序重写该 m3u。
 */
RhErr rh_manage_add_file(RhStore *store, const char *library_root,
                         const char *game_id, const char *kind,
                         const char *source_path, RhManageFileResult *out);

/*
 * 重命名单个文件：磁盘改名 + 库记录更新。new_name 只接受不含路径分隔符的
 * 基本文件名，媒体的目录前缀保持不变。扩展名允许改变（GUI 会先给警示，
 * 是否继续由用户决定）；ROM 改名后游戏目录里已有的 m3u 会按新名字重写。
 */
RhErr rh_manage_rename_file(RhStore *store, const char *library_root,
                            const char *game_id, const char *kind,
                            const char *old_name, const char *new_name);

/*
 * 按现有 disc_no 排序后重排为 1..n（disc_no=0 的不参与），
 * 两个以上不同碟号则把 is_multi_disc 置 1。
 */
RhErr rh_manage_renumber_discs(RhStore *store, const char *id);

/* patch_type 只接受 ""/generic/platform/mixed。 */
RhErr rh_manage_set_patch_type(RhStore *store, const char *id, const char *patch_type);

/* 统计（委托 store，保持 SQL 唯一入口）。 */
RhErr      rh_manage_stats(RhStore *store, RhLibStats *out, RhErr *out_err);
GPtrArray *rh_manage_stats_by_platform(RhStore *store, RhErr *out_err);

/* ---------------------------------------------------------------------------
 * 完整性检查：只读探测库根目录下的文件是否存在、大小是否与记录一致。
 * 非 UTF-8 文件名按显示名检查（原始字节定位留给导入/导出路径）。
 * ------------------------------------------------------------------------- */
typedef enum {
    RH_INTEGRITY_MISSING_DIR = 1,
    RH_INTEGRITY_MISSING_ROM = 2,
    RH_INTEGRITY_SIZE_MISMATCH = 3,
    RH_INTEGRITY_MISSING_MEDIA = 4
} RhIntegrityKind;

typedef struct {
    gchar            *game_id;
    gchar            *path;      /* 相对库根目录 */
    RhIntegrityKind   kind;
    gint64            expected;
    gint64            actual;
} RhIntegrityIssue;

typedef struct {
    GPtrArray *issues;       /* RhIntegrityIssue* */
    gint64     games_checked;
    gint64     roms_checked;
    gint64     media_checked;
} RhIntegrityReport;

RhIntegrityReport *rh_integrity_report_new(void);
void               rh_integrity_report_free(RhIntegrityReport *report);
void               rh_integrity_issue_free(RhIntegrityIssue *issue);

RhErr rh_manage_integrity(RhStore *store, const char *library_root,
                          RhIntegrityReport *out, RhErr *out_err);

#endif /* RH_MANAGE_H */
