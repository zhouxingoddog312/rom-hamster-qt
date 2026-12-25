#include "trash.h"

#include <errno.h>
#include <string.h>

#include <glib/gstdio.h>

#ifdef G_OS_WIN32
#include <glib/gwin32.h>
#endif

#define RH_TRASH_DOMAIN "romham/trash"

static gchar *now_text(void)
{
    GDateTime *now = g_date_time_new_now_local();
    gchar *text = g_date_time_format(now, "%Y-%m-%d %H:%M:%S");
    g_date_time_unref(now);
    return text;
}

static gboolean ensure_parent_dir(const gchar *path)
{
    gchar *parent = g_path_get_dirname(path);
    gboolean ok = g_mkdir_with_parents(parent, 0755) == 0;
    g_free(parent);
    return ok;
}

static gboolean move_path(const gchar *src, const gchar *dst)
{
    if (!ensure_parent_dir(dst))
        return FALSE;
    /* 文件可能被别的程序短暂占用（例如视频分页刚在内嵌播放器里放过，
     * Windows 上会返回 EACCES）：稍等重试几次再判定失败。 */
    for (int attempt = 0; attempt < 5; attempt++) {
        if (g_rename(src, dst) == 0)
            return TRUE;
        if (errno != EACCES && errno != EBUSY && errno != EPERM)
            break;
        g_usleep(60 * 1000);
    }
    g_log(RH_TRASH_DOMAIN, G_LOG_LEVEL_WARNING, "无法移动 %s → %s: %s",
          src, dst, g_strerror(errno));
    return FALSE;
}

static gboolean remove_path_recursive(const gchar *path)
{
    GStatBuf st;
    if (g_lstat(path, &st) != 0)
        return TRUE; /* 已经不存在，视为成功 */

    if (!S_ISDIR(st.st_mode))
        return g_remove(path) == 0;

    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir == NULL)
        return FALSE;

    gboolean ok = TRUE;
    const gchar *name = NULL;
    while ((name = g_dir_read_name(dir)) != NULL) {
        gchar *child = g_build_filename(path, name, NULL);
        if (!remove_path_recursive(child))
            ok = FALSE;
        g_free(child);
    }
    g_dir_close(dir);
    return ok && g_rmdir(path) == 0;
}

/* 目标被占用时找一个 "stem (n).ext"。 */
static gchar *coexist_name(const gchar *dir, const gchar *filename)
{
    gchar *base = g_path_get_basename(filename);
    const gchar *dot = strrchr(base, '.');
    gchar *stem = dot != NULL ? g_strndup(base, (gsize)(dot - base))
                              : g_strdup(base);
    gchar *ext = dot != NULL ? g_strdup(dot) : g_strdup("");

    gchar *result = NULL;
    for (guint n = 2; n < 1000; n++) {
        gchar *candidate = g_strdup_printf("%s (%u)%s", stem, n, ext);
        gchar *full = g_build_filename(dir, candidate, NULL);
        gboolean exists = g_file_test(full, G_FILE_TEST_EXISTS);
        g_free(full);
        if (!exists) {
            result = candidate;
            break;
        }
        g_free(candidate);
    }
    if (result == NULL)
        result = g_strdup(base);
    g_free(base);
    g_free(stem);
    g_free(ext);
    return result;
}

static gchar *trash_rel_for(const gchar *id, const gchar *name)
{
    return g_strdup_printf(".trash/%s/%s", id, name);
}

static void undo_move(const gchar *from, const gchar *to)
{
    if (from == NULL || to == NULL)
        return;
    if (!g_file_test(from, G_FILE_TEST_EXISTS))
        return;
    if (!move_path(from, to)) {
        g_log(RH_TRASH_DOMAIN, G_LOG_LEVEL_WARNING,
              "回滚移动失败，文件留在回收目录: %s", from);
    }
}

RhErr rh_trash_game(RhStore *store, const char *root, const char *game_id,
                    gchar **out_trash_id)
{
    if (out_trash_id != NULL)
        *out_trash_id = NULL;
    if (store == NULL || root == NULL || game_id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (game == NULL)
        return err != RH_OK ? err : RH_ERR_NOT_FOUND;

    gint64 size = 0;
    store_game_total_size(store, game_id, &size);

    gchar *id = g_uuid_string_random();
    gchar *src = g_build_filename(root, game->dir_path, NULL);
    gchar *id_dir = g_build_filename(root, ".trash", id, NULL);
    gchar *base = g_path_get_basename(game->dir_path);
    gchar *dst = g_build_filename(id_dir, base, NULL);

    gboolean moved = FALSE;
    gchar *rel = g_strdup("");
    if (g_file_test(src, G_FILE_TEST_EXISTS)) {
        if (!move_path(src, dst)) {
            g_free(id);
            g_free(src);
            g_free(id_dir);
            g_free(base);
            g_free(dst);
            g_free(rel);
            rh_game_free(game);
            return RH_ERR_IO;
        }
        moved = TRUE;
        g_free(rel);
        rel = trash_rel_for(id, base);
    }

    RhTrashItem item = {0};
    item.id = id;
    item.kind = (gchar *)"game";
    item.game_id = game->id;
    item.game_name = game->name;
    item.platform = game->platform;
    item.dir_path = game->dir_path;
    item.trash_rel = rel;
    item.size = size;
    item.deleted_at = now_text();

    gboolean own_tx = !store_in_transaction(store);
    if (own_tx) {
        err = store_begin(store);
        if (err == RH_OK)
            err = store_trash_meta_insert(store, &item);
        if (err == RH_OK)
            err = store_trash_snapshot_game(store, id, game_id);
        if (err == RH_OK)
            err = store_game_delete(store, game_id);
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    } else {
        err = store_trash_meta_insert(store, &item);
        if (err == RH_OK)
            err = store_trash_snapshot_game(store, id, game_id);
        if (err == RH_OK)
            err = store_game_delete(store, game_id);
    }

    if (err != RH_OK && moved)
        undo_move(dst, src);

    if (err == RH_OK && out_trash_id != NULL)
        *out_trash_id = g_strdup(id);

    g_free(item.deleted_at);
    g_free(rel);
    g_free(id);
    g_free(src);
    g_free(id_dir);
    g_free(base);
    g_free(dst);
    rh_game_free(game);
    return err;
}

static RhErr trash_single_file(RhStore *store, const char *root,
                               const char *dir_path, const char *filename,
                               const char *media_kind, gboolean snapshot,
                               gboolean delete_row, gchar **out_trash_id)
{
    RhErr err = RH_OK;
    RhGame *game = store_game_get_by_dir(store, dir_path, &err);
    if (game == NULL && err != RH_OK)
        return err;
    /* 导入覆盖时目录里可能还没有对应记录：只搬文件进回收库，不写行快照。 */

    int count = game != NULL ? store_game_file_count(store, game->id) : 0;
    gboolean last = snapshot && count <= 1;

    gchar *src = g_build_filename(root, dir_path, filename, NULL);

    /* 文件已不在磁盘上（用户在文件管理器里手动删过）：没有东西可进回收库，
     * 只删掉库里的这条记录，不制造一条指向空文件的回收库条目。 */
    if (!g_file_test(src, G_FILE_TEST_EXISTS)) {
        RhErr del = RH_ERR_NOT_FOUND;
        if (delete_row && game != NULL) {
            gboolean own_tx = !store_in_transaction(store);
            if (own_tx && store_begin(store) != RH_OK) {
                del = RH_ERR_DB;
            } else {
                del = store_delete_file_row(store, dir_path, filename,
                                            media_kind);
                if (own_tx) {
                    if (del == RH_OK)
                        del = store_commit(store);
                    else
                        store_rollback(store);
                }
            }
        }
        g_free(src);
        rh_game_free(game);
        return del;
    }

    GStatBuf st;
    gint64 size = g_stat(src, &st) == 0 ? (gint64)st.st_size : 0;

    gchar *id = g_uuid_string_random();
    gchar *id_dir = g_build_filename(root, ".trash", id, NULL);
    gchar *base = g_path_get_basename(filename);
    gchar *dst = g_build_filename(id_dir, base, NULL);

    gboolean moved = FALSE;
    gchar *rel = g_strdup("");
    if (g_file_test(src, G_FILE_TEST_EXISTS)) {
        if (!move_path(src, dst)) {
            g_free(id);
            g_free(src);
            g_free(id_dir);
            g_free(base);
            g_free(dst);
            g_free(rel);
            rh_game_free(game);
            return RH_ERR_IO;
        }
        moved = TRUE;
        g_free(rel);
        rel = trash_rel_for(id, base);
    }

    RhTrashItem item = {0};
    item.id = id;
    item.kind = (gchar *)"file";
    item.game_id = game != NULL ? game->id : (gchar *)"";
    item.game_name = game != NULL ? game->name : NULL;
    item.platform = game != NULL ? game->platform : NULL;
    item.dir_path = game != NULL ? game->dir_path : (gchar *)dir_path;
    item.filename = (gchar *)filename;
    item.media_kind = (gchar *)media_kind;
    item.trash_rel = rel;
    item.size = size;
    item.deleted_at = now_text();

    gboolean own_tx = !store_in_transaction(store);
    if (own_tx && store_begin(store) != RH_OK) {
        if (moved)
            undo_move(dst, src);
        g_free(item.deleted_at);
        g_free(rel);
        g_free(id);
        g_free(src);
        g_free(id_dir);
        g_free(base);
        g_free(dst);
        rh_game_free(game);
        return RH_ERR_DB;
    }

    err = store_trash_meta_insert(store, &item);
    if (err == RH_OK && snapshot && game != NULL) {
        if (last)
            err = store_trash_snapshot_game(store, id, game->id);
        else if (media_kind != NULL)
            err = store_trash_snapshot_media(store, id, game->id, media_kind,
                                             filename);
        else
            err = store_trash_snapshot_rom(store, id, game->id, filename);
    }
    if (err == RH_OK && snapshot && delete_row && game != NULL) {
        /* 最后一行会被 store_delete_file_row 连带清理空游戏。 */
        err = store_delete_file_row(store, dir_path, filename, media_kind);
    }

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    if (err != RH_OK && moved)
        undo_move(dst, src);

    if (err == RH_OK && out_trash_id != NULL)
        *out_trash_id = g_strdup(id);

    g_free(item.deleted_at);
    g_free(rel);
    g_free(id);
    g_free(src);
    g_free(id_dir);
    g_free(base);
    g_free(dst);
    rh_game_free(game);
    return err;
}

RhErr rh_trash_file(RhStore *store, const char *root, const char *dir_path,
                    const char *filename, const char *media_kind,
                    gchar **out_trash_id)
{
    if (out_trash_id != NULL)
        *out_trash_id = NULL;
    if (store == NULL || root == NULL || dir_path == NULL || filename == NULL)
        return RH_ERR_INVALID;
    return trash_single_file(store, root, dir_path, filename, media_kind,
                             TRUE, TRUE, out_trash_id);
}

RhErr rh_trash_discard_file(RhStore *store, const char *root,
                            const char *dir_path, const char *filename,
                            const char *media_kind)
{
    if (store == NULL || root == NULL || dir_path == NULL || filename == NULL)
        return RH_ERR_INVALID;
    /* 保留记录（移入回收库/替换旧文件），但同样快照该行：以后若记录被删，
     * 回收库仍能把它完整还原回来。 */
    return trash_single_file(store, root, dir_path, filename, media_kind,
                             TRUE, FALSE, NULL);
}

RhErr rh_trash_restore(RhStore *store, const char *root, const char *trash_id,
                       gchar **out_message)
{
    if (out_message != NULL)
        *out_message = NULL;
    if (store == NULL || root == NULL || trash_id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhTrashItem *item = NULL;
    err = store_trash_get(store, trash_id, &item);
    if (err != RH_OK)
        return err;
    if (item == NULL)
        return RH_ERR_NOT_FOUND;

    gboolean is_game = g_strcmp0(item->kind, "game") == 0;

    gchar *src = item->trash_rel != NULL && item->trash_rel[0] != '\0'
        ? g_build_filename(root, item->trash_rel, NULL)
        : NULL;

    gchar *target = NULL;
    gchar *override = NULL;
    if (is_game) {
        target = g_build_filename(root, item->dir_path, NULL);
        if (g_file_test(target, G_FILE_TEST_EXISTS)) {
            g_free(src);
            g_free(target);
            rh_trash_item_free(item);
            return RH_ERR_EXISTS;
        }
    } else {
        gchar *game_dir = g_build_filename(root, item->dir_path, NULL);
        gchar *name = g_strdup(item->filename);
        target = g_build_filename(game_dir, name, NULL);
        if (g_file_test(target, G_FILE_TEST_EXISTS)) {
            /* 媒体记录带子目录前缀（covers/x.png）：共存名必须落在同一
             * 子目录里，记录里的 filename 也要保留前缀。 */
            gchar *subdir = g_path_get_dirname(item->filename);
            gboolean flat = g_strcmp0(subdir, ".") == 0;
            gchar *sub_abs = flat ? g_strdup(game_dir)
                                  : g_build_filename(game_dir, subdir, NULL);
            gchar *new_base = coexist_name(sub_abs, item->filename);
            g_free(name);
            name = flat ? g_strdup(new_base)
                        : g_strconcat(subdir, "/", new_base, NULL);
            g_free(sub_abs);
            g_free(new_base);
            g_free(subdir);
            g_free(target);
            target = g_build_filename(game_dir, name, NULL);
            override = g_strdup(name);
        }
        g_free(name);
        g_free(game_dir);
    }

    gboolean moved = FALSE;
    if (src != NULL && g_file_test(src, G_FILE_TEST_EXISTS)) {
        if (!move_path(src, target)) {
            g_free(src);
            g_free(target);
            g_free(override);
            rh_trash_item_free(item);
            return RH_ERR_IO;
        }
        moved = TRUE;
    }

    gboolean own_tx = !store_in_transaction(store);
    if (own_tx) {
        err = store_begin(store);
        if (err != RH_OK) {
            if (moved)
                undo_move(target, src);
            g_free(src);
            g_free(target);
            g_free(override);
            rh_trash_item_free(item);
            return err;
        }
    }

    if (err == RH_OK && !is_game && item->game_id != NULL
        && item->game_id[0] != '\0') {
        /* 文件条目可能是在游戏已被整体删掉之后还原的：补一条最小游戏
         * 记录，否则写 roms/media 会触发外键失败。 */
        gboolean exists = store_game_id_exists(store, item->game_id, &err);
        if (err == RH_OK && !exists) {
            err = store_trash_ensure_game(store, item->game_id,
                                          item->platform, item->game_name,
                                          item->dir_path);
        }
    }
    if (err == RH_OK) {
        const gchar *rom_override = (item->media_kind == NULL) ? override : NULL;
        const gchar *media_override = (item->media_kind != NULL) ? override : NULL;
        err = store_trash_restore_rows(store, trash_id, item->game_id,
                                       rom_override, media_override);
    }
    if (err == RH_OK)
        err = store_trash_delete_rows(store, trash_id);

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }

    if (err != RH_OK && moved)
        undo_move(target, src);

    if (err == RH_OK) {
        /* 条目目录搬空后一并清理，避免 .trash 里留下空 UUID 目录。 */
        gchar *id_dir = g_build_filename(root, ".trash", trash_id, NULL);
        g_rmdir(id_dir);
        g_free(id_dir);
    }

    if (err == RH_OK && out_message != NULL && override != NULL) {
        *out_message = g_strdup_printf(
            "目标同名，已还原为 %s", override);
    }

    g_free(src);
    g_free(target);
    g_free(override);
    rh_trash_item_free(item);
    return err;
}

RhErr rh_trash_purge(RhStore *store, const char *root, const char *trash_id)
{
    if (store == NULL || root == NULL || trash_id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhTrashItem *item = NULL;
    err = store_trash_get(store, trash_id, &item);
    if (err != RH_OK)
        return err;
    if (item == NULL)
        return RH_ERR_NOT_FOUND;

    /* 整个条目目录一起删掉（含目录型条目），不留空 UUID 目录。 */
    gchar *id_dir = g_build_filename(root, ".trash", trash_id, NULL);
    if (!remove_path_recursive(id_dir)) {
        g_free(id_dir);
        rh_trash_item_free(item);
        return RH_ERR_IO;
    }
    g_free(id_dir);

    err = store_trash_delete_rows(store, trash_id);
    rh_trash_item_free(item);
    return err;
}

RhErr rh_trash_clear(RhStore *store, const char *root)
{
    if (store == NULL || root == NULL)
        return RH_ERR_INVALID;

    RhErr first_error = RH_OK;
    RhErr list_err = RH_OK;
    GPtrArray *items = store_trash_list(store, &list_err);
    if (list_err != RH_OK) {
        g_ptr_array_unref(items);
        return list_err;
    }

    for (guint i = 0; i < items->len; i++) {
        RhTrashItem *item = g_ptr_array_index(items, i);
        RhErr err = rh_trash_purge(store, root, item->id);
        if (err != RH_OK && first_error == RH_OK)
            first_error = err;
    }
    g_ptr_array_unref(items);
    /* 全部清空后再尝试移除空的 .trash 目录（非空则忽略）。 */
    gchar *trash_root = g_build_filename(root, ".trash", NULL);
    g_rmdir(trash_root);
    g_free(trash_root);
    return first_error;
}

GPtrArray *rh_trash_list(RhStore *store, RhErr *out_err)
{
    return store_trash_list(store, out_err);
}
