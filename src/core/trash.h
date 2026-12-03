/*
 * trash.h —— 库内回收库（ARCHITECTURE.md §3.6、§5.1）
 *
 * 删除游戏或单个文件时，文件移到 <root>/.trash/<id>/，记录快照写进
 * trash_* 表（SQL 在 store.c）。还原把文件搬回原位并按快照重建记录；
 * 彻底删除才真正移除文件与快照。
 */
#ifndef RH_TRASH_H
#define RH_TRASH_H

#include <glib.h>

#include "store.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 把整个游戏连同目录移入回收库。目录不存在时只移除记录（还原时只重建
 * 记录，文件仍需用户自行找回）。成功时 *out_trash_id 由调用方 g_free。
 */
RhErr rh_trash_game(RhStore *store, const char *root, const char *game_id,
                    gchar **out_trash_id);

/*
 * 把单个 ROM/媒体文件移入回收库。media_kind 为 NULL 表示 ROM。
 * 若是该游戏最后一个文件，游戏记录与剩余元数据一并快照，还原时一起恢复。
 */
RhErr rh_trash_file(RhStore *store, const char *root, const char *dir_path,
                    const char *filename, const char *media_kind,
                    gchar **out_trash_id);

/*
 * 只搬文件、不快照记录：替换文件前把旧内容放进回收库，记录行随后更新。
 * 还原时只恢复文件，不重建记录。
 */
RhErr rh_trash_discard_file(RhStore *store, const char *root,
                            const char *dir_path, const char *filename,
                            const char *media_kind);

/*
 * 还原一条回收库条目。成功时 *out_message（可为 NULL）描述实际结果，
 * 例如文件因重名被还原为 "name (2).ext"。调用方负责 g_free。
 */
RhErr rh_trash_restore(RhStore *store, const char *root, const char *trash_id,
                       gchar **out_message);

/* 彻底删除一条（文件 + 快照）。 */
RhErr rh_trash_purge(RhStore *store, const char *root, const char *trash_id);

/* 清空回收库；返回第一个错误，已成功清理的条目不会回滚。 */
RhErr rh_trash_clear(RhStore *store, const char *root);

/* 回收库列表，按删除时间倒序；调用方 g_ptr_array_unref。 */
GPtrArray *rh_trash_list(RhStore *store, RhErr *out_err);

#ifdef __cplusplus
}
#endif

#endif /* RH_TRASH_H */
