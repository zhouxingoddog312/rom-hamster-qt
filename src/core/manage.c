#include "manage.h"

#include <glib/gstdio.h>
#include <stdio.h>
#include <string.h>

#include "dat.h"
#include "import.h"
#include "rh-hash.h"
#include "rh-str.h"
#include "trash.h"

static gboolean path_is_relative_safe(const char *path)
{
    if (path == NULL || path[0] == '\0')
        return FALSE;
    if (g_path_is_absolute(path) || path[0] == '/' || path[0] == '\\')
        return FALSE;
    if (g_strrstr(path, "..") != NULL)
        return FALSE;
    return TRUE;
}

/* 递归删除目录；只接受调用方已校验过的路径。 */
static RhErr remove_tree(const char *path)
{
    if (!g_file_test(path, G_FILE_TEST_EXISTS))
        return RH_OK;

    if (!g_file_test(path, G_FILE_TEST_IS_DIR))
        return g_remove(path) == 0 ? RH_OK : RH_ERR_IO;

    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir == NULL)
        return RH_ERR_IO;

    RhErr err = RH_OK;
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        gchar *child = g_build_filename(path, name, NULL);
        RhErr child_err = remove_tree(child);
        if (child_err != RH_OK)
            err = child_err;
        g_free(child);
    }
    g_dir_close(dir);

    if (g_rmdir(path) != 0)
        err = RH_ERR_IO;
    return err;
}

RhErr rh_manage_update(RhStore *store, const RhGame *game)
{
    if (store == NULL || game == NULL || game->id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    if (!store_game_id_exists(store, game->id, &err))
        return err != RH_OK ? err : RH_ERR_NOT_FOUND;
    return store_game_update(store, game);
}

RhErr rh_manage_delete(RhStore *store, const char *id,
                       const char *library_root, gboolean delete_files)
{
    if (store == NULL || id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;

    gchar *dir = NULL;
    if (delete_files) {
        if (library_root == NULL || !path_is_relative_safe(game->dir_path)) {
            rh_game_free(game);
            return RH_ERR_INVALID;
        }
        dir = g_build_filename(library_root, game->dir_path, NULL);
    }
    rh_game_free(game);

    err = store_game_delete(store, id);
    if (err == RH_OK && dir != NULL)
        err = remove_tree(dir);

    g_free(dir);
    return err;
}

void rh_manage_file_result_clear(RhManageFileResult *result)
{
    if (result == NULL)
        return;
    g_free(result->target_path);
    result->target_path = NULL;
}

static const char *file_extension(const char *name)
{
    const char *base = strrchr(name, '/');
    base = base != NULL ? base + 1 : name;
    const char *dot = strrchr(base, '.');
    return dot != NULL ? dot : "";
}

static gboolean extension_matches(const char *a, const char *b)
{
    const char *ea = file_extension(a);
    const char *eb = file_extension(b);
    return ea[0] != '\0' && eb[0] != '\0' && g_ascii_strcasecmp(ea, eb) == 0;
}

/* 流式复制；g_fopen 在 Windows 上走宽字符，不经 ANSI。 */
static RhErr copy_file_stream(const char *src, const char *dst)
{
    FILE *in = g_fopen(src, "rb");
    if (in == NULL)
        return RH_ERR_IO;
    FILE *out = g_fopen(dst, "wb");
    if (out == NULL) {
        fclose(in);
        return RH_ERR_IO;
    }

    RhErr err = RH_OK;
    char buf[256 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            err = RH_ERR_IO;
            break;
        }
    }
    if (ferror(in))
        err = RH_ERR_IO;
    if (fclose(out) != 0)
        err = RH_ERR_IO;
    fclose(in);
    if (err != RH_OK)
        g_remove(dst);
    return err;
}

/* 找到指定记录，返回其旧 SHA1（无记录返回 NULL 且 *found 为 FALSE）。 */
static gchar *find_old_sha1(RhStore *store, const char *game_id,
                            const char *kind, const char *filename,
                            gboolean *found, RhErr *out_err)
{
    *found = FALSE;
    *out_err = RH_OK;
    gchar *sha1 = NULL;

    if (kind == NULL) {
        GPtrArray *roms = store_roms_for_game(store, game_id, out_err);
        if (*out_err != RH_OK) {
            g_ptr_array_unref(roms);
            return NULL;
        }
        for (guint i = 0; i < roms->len; i++) {
            RhRomFile *rom = g_ptr_array_index(roms, i);
            if (g_strcmp0(rom->filename, filename) == 0) {
                *found = TRUE;
                sha1 = g_strdup(rom->sha1);
                break;
            }
        }
        g_ptr_array_unref(roms);
    } else {
        GPtrArray *media = store_media_for_game(store, game_id, kind, out_err);
        if (*out_err != RH_OK) {
            g_ptr_array_unref(media);
            return NULL;
        }
        for (guint i = 0; i < media->len; i++) {
            RhMediaFile *item = g_ptr_array_index(media, i);
            if (g_strcmp0(item->filename, filename) == 0) {
                *found = TRUE;
                sha1 = g_strdup(item->sha1);
                break;
            }
        }
        g_ptr_array_unref(media);
    }
    return sha1;
}

RhErr rh_manage_install_file(RhStore *store, const char *library_root,
                             const char *game_id, const char *kind,
                             const char *filename, const char *source_path,
                             gboolean replace, RhManageFileResult *out)
{
    if (store == NULL || library_root == NULL || game_id == NULL ||
        filename == NULL || source_path == NULL)
        return RH_ERR_INVALID;
    if (kind != NULL && !rh_media_kind_valid(kind))
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;
    if (!path_is_relative_safe(game->dir_path)) {
        rh_game_free(game);
        return RH_ERR_INVALID;
    }

    gboolean found = FALSE;
    gchar *old_sha1 = find_old_sha1(store, game_id, kind, filename, &found, &err);
    if (err != RH_OK || !found) {
        g_free(old_sha1);
        rh_game_free(game);
        return err != RH_OK ? err : RH_ERR_NOT_FOUND;
    }

    /* 类型检查：源必须是普通文件，且扩展名与该槽位一致。 */
    if (!g_file_test(source_path, G_FILE_TEST_IS_REGULAR) ||
        !extension_matches(source_path, filename)) {
        g_free(old_sha1);
        rh_game_free(game);
        return RH_ERR_INVALID;
    }

    gchar *target = g_build_filename(library_root, game->dir_path, filename, NULL);
    gboolean exists = g_file_test(target, G_FILE_TEST_EXISTS);
    if (exists && !replace) {
        g_free(old_sha1);
        rh_game_free(game);
        g_free(target);
        return RH_ERR_EXISTS;
    }

    gchar *parent = g_path_get_dirname(target);
    if (g_mkdir_with_parents(parent, 0755) != 0)
        err = RH_ERR_IO;
    g_free(parent);

    gchar *tmp = g_strdup_printf("%s.rh-tmp-%u", target, g_random_int());
    if (err == RH_OK)
        err = copy_file_stream(source_path, tmp);

    RhHashResult hash;
    rh_hash_result_clear(&hash);
    if (err == RH_OK)
        err = rh_hash_file(tmp, NULL, &hash);

    /* 被替换的旧文件进库内回收库，而不是直接删除。 */
    if (err == RH_OK && exists)
        err = rh_trash_discard_file(store, library_root, game->dir_path,
                                    filename, kind);
    if (err == RH_OK && g_rename(tmp, target) != 0)
        err = RH_ERR_IO;
    if (err != RH_OK)
        g_remove(tmp);

    if (err == RH_OK) {
        gchar crc[9];
        g_snprintf(crc, sizeof crc, "%08x", hash.crc32);
        if (kind == NULL) {
            err = store_rom_replace_hashes(store, game_id, filename,
                                           (gint64)hash.size, crc,
                                           hash.md5, hash.sha1);
        } else {
            err = store_media_set_hash(store, game_id, kind, filename,
                                       (gint64)hash.size, crc, hash.sha1);
        }
    }

    if (err == RH_OK && out != NULL) {
        out->target_path = g_strdup(target);
        out->size = (gint64)hash.size;
        out->replaced = exists;
        out->hash_changed = old_sha1 != NULL && old_sha1[0] != '\0' &&
                            g_strcmp0(old_sha1, hash.sha1) != 0;
    }

    g_free(tmp);
    g_free(target);
    g_free(old_sha1);
    rh_game_free(game);
    return err;
}

/* 多碟游戏新增碟后，若游戏目录里已有 m3u，按碟号顺序重写，保证播放列表
 * 仍包含全部碟。没有 m3u 就不生成（m3u 只在导入时按设置生成）。 */
static void refresh_existing_playlists(RhStore *store, const char *library_root,
                                       const RhGame *game)
{
    gchar *dir = g_build_filename(library_root, game->dir_path, NULL);
    GDir *handle = g_dir_open(dir, 0, NULL);
    if (handle == NULL) {
        g_free(dir);
        return;
    }
    GPtrArray *playlists = g_ptr_array_new_with_free_func(g_free);
    const gchar *name;
    while ((name = g_dir_read_name(handle)) != NULL) {
        if (g_str_has_suffix(name, ".m3u"))
            g_ptr_array_add(playlists, g_strdup(name));
    }
    g_dir_close(handle);
    if (playlists->len == 0) {
        g_ptr_array_free(playlists, TRUE);
        g_free(dir);
        return;
    }

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, game->id, &err);
    if (err != RH_OK) {
        g_ptr_array_free(playlists, TRUE);
        g_free(dir);
        return;
    }

    GString *text = g_string_new(NULL);
    for (guint i = 0; i < roms->len; i++) {
        const RhRomFile *rom = g_ptr_array_index(roms, i);
        if (rom->filename != NULL && !g_str_has_suffix(rom->filename, ".m3u"))
            g_string_append_printf(text, "%s\n", rom->filename);
    }

    for (guint i = 0; i < playlists->len; i++) {
        gchar *path = g_build_filename(dir,
                                       g_ptr_array_index(playlists, i), NULL);
        gchar *tmp = g_strdup_printf("%s.rh-tmp-%u", path, g_random_int());
        if (g_file_set_contents(tmp, text->str, (gssize)text->len, NULL)) {
            g_remove(path);
            g_rename(tmp, path);
        } else {
            g_remove(tmp);
        }
        g_free(tmp);
        g_free(path);
    }
    g_string_free(text, TRUE);
    g_ptr_array_unref(roms);
    g_ptr_array_free(playlists, TRUE);
    g_free(dir);
}

/* 按库内 ROM 记录重写游戏目录里已有的 m3u：删除/补入碟后调用，避免 m3u 里
 * 残留已删除的碟名。游戏已不存在（删掉了最后一行）时什么也不做。 */
void rh_manage_refresh_playlists(RhStore *store, const char *library_root,
                                 const char *game_id)
{
    if (store == NULL || library_root == NULL || game_id == NULL)
        return;
    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (game == NULL || err != RH_OK) {
        rh_game_free(game);
        return;
    }
    if (path_is_relative_safe(game->dir_path))
        refresh_existing_playlists(store, library_root, game);
    rh_game_free(game);
}

/* 在文件名后加“ (N)”后缀（保留扩展名），与导入共存时的编号规则一致。 */
static gchar *suffix_name(const gchar *name, gint index)
{
    const gchar *dot = strrchr(name, '.');
    if (dot == NULL || dot == name)
        return g_strdup_printf("%s (%d)", name, index);
    return g_strdup_printf("%.*s (%d)%s", (gint)(dot - name), name, index, dot);
}

/* 媒体共存名用 “-1”“-2”（与导入落盘一致）：括号编号会让前端把它当成另一个
 * ROM 名，媒体就找不到了。 */
static gchar *media_suffix_name(const gchar *name, gint index)
{
    const gchar *dot = strrchr(name, '.');
    if (dot == NULL || dot == name)
        return g_strdup_printf("%s-%d", name, index);
    return g_strdup_printf("%.*s-%d%s", (gint)(dot - name), name, index, dot);
}

/*
 * 追加一个新文件记录：该分页该类型原本没有这个文件（未选中任何行时点“补入”）。
 * 命名沿用导入逻辑：文件名先做非法字符清洗；ROM 唯一命中 DAT 时改用 DAT 标准名；
 * 媒体改名为「主 ROM 主干 + 源扩展名」（补丁保留源文件名）；与已有记录或磁盘文件
 * 重名时 ROM 按 “ (2)”“ (3)”、媒体按 “-1”“-2” 编号共存，绝不覆盖。媒体记录名
 * 自动带 "<kind>/" 前缀。ROM 追加成功且游戏目录已有 m3u 时按碟号重写该 m3u。
 */
RhErr rh_manage_add_file(RhStore *store, const char *library_root,
                         const char *game_id, const char *kind,
                         const char *source_path, RhManageFileResult *out)
{
    if (store == NULL || library_root == NULL || game_id == NULL ||
        source_path == NULL)
        return RH_ERR_INVALID;
    if (kind != NULL && !rh_media_kind_valid(kind))
        return RH_ERR_INVALID;
    if (!g_file_test(source_path, G_FILE_TEST_IS_REGULAR))
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;
    if (!path_is_relative_safe(game->dir_path)) {
        rh_game_free(game);
        return RH_ERR_INVALID;
    }

    gchar *raw_base = g_path_get_basename(source_path);
    gchar *name = rh_str_sanitize_component(raw_base);
    g_free(raw_base);
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        g_free(name);
        rh_game_free(game);
        return RH_ERR_INVALID;
    }

    /* 媒体沿用导入落盘命名：<主 ROM 主干><源扩展名>，前端才能按 ROM 名找到它。
     * 补丁保持源文件名（与导入 patcher/ 落盘一致）。 */
    const gboolean media_naming = kind != NULL && strcmp(kind, "patcher") != 0;
    if (media_naming) {
        gchar *stem = rh_import_media_stem(store, game);
        gchar *ext = rh_str_extension(name);
        gchar *renamed = g_strconcat(stem, ext != NULL ? ext : "", NULL);
        g_free(stem);
        g_free(ext);
        g_free(name);
        name = renamed;
    }

    /* 先算哈希：ROM 唯一命中 DAT 时按导入逻辑改用标准文件名。 */
    RhHashResult hash;
    rh_hash_result_clear(&hash);
    err = rh_hash_file(source_path, NULL, &hash);
    gint64 dat_id = 0;
    gchar *dat_name = NULL;
    if (err == RH_OK && kind == NULL) {
        GPtrArray *matches = NULL;
        RhErr dat_err = RH_OK;
        RhDatMatchKind match = rh_dat_match(store, &hash, game->platform,
                                            &matches, &dat_err);
        if (dat_err == RH_OK && match == RH_DAT_MATCH_UNIQUE && matches != NULL &&
            matches->len == 1) {
            RhDatMatch *item = g_ptr_array_index(matches, 0);
            if (item->entry->rom_name != NULL) {
                gchar *safe = rh_str_sanitize_component(item->entry->rom_name);
                if (safe[0] != '\0') {
                    g_free(name);
                    name = safe;
                    safe = NULL;
                    dat_id = item->dat_id;
                    dat_name = g_strdup(item->entry->rom_name);
                }
                g_free(safe);
            }
        }
        if (matches != NULL)
            g_ptr_array_unref(matches);
    }

    /* 现有记录：用于重名检测与追加排序号。 */
    GPtrArray *existing = kind == NULL
        ? store_roms_for_game(store, game_id, &err)
        : store_media_for_game(store, game_id, kind, &err);
    if (err != RH_OK) {
        g_ptr_array_unref(existing);
        g_free(dat_name);
        g_free(name);
        rh_game_free(game);
        return err;
    }
    const gint next_sort = (gint)existing->len;

    gchar *record = NULL;
    gchar *target = NULL;
    for (gint attempt = 0; attempt < 100 && record == NULL; attempt++) {
        gchar *candidate = NULL;
        if (attempt == 0)
            candidate = g_strdup(name);
        else if (media_naming)
            candidate = media_suffix_name(name, attempt);
        else
            candidate = suffix_name(name, attempt + 1);
        gchar *cand_record = kind != NULL
            ? g_strdup_printf("%s/%s", kind, candidate) : g_strdup(candidate);
        gboolean clash = FALSE;
        for (guint i = 0; i < existing->len && !clash; i++) {
            const gchar *have = kind == NULL
                ? ((const RhRomFile *)g_ptr_array_index(existing, i))->filename
                : ((const RhMediaFile *)g_ptr_array_index(existing, i))->filename;
            clash = g_strcmp0(have, cand_record) == 0;
        }
        gchar *cand_target = g_build_filename(library_root, game->dir_path,
                                              cand_record, NULL);
        if (!clash && !g_file_test(cand_target, G_FILE_TEST_EXISTS)) {
            record = cand_record;
            target = cand_target;
        } else {
            g_free(cand_target);
            g_free(cand_record);
        }
        g_free(candidate);
    }
    g_ptr_array_unref(existing);

    if (record == NULL) {
        err = RH_ERR_EXISTS;
        goto done;
    }

    gchar *parent = g_path_get_dirname(target);
    if (g_mkdir_with_parents(parent, 0755) != 0)
        err = RH_ERR_IO;
    g_free(parent);

    gchar *tmp = g_strdup_printf("%s.rh-tmp-%u", target, g_random_int());
    if (err == RH_OK)
        err = copy_file_stream(source_path, tmp);
    if (err == RH_OK && g_rename(tmp, target) != 0)
        err = RH_ERR_IO;
    if (err != RH_OK)
        g_remove(tmp);

    if (err == RH_OK) {
        gchar crc[9];
        g_snprintf(crc, sizeof crc, "%08x", hash.crc32);
        const gchar *stored = kind == NULL
            ? record : record + strlen(kind) + 1;
        GPtrArray *roms = NULL;
        GPtrArray *media = NULL;
        if (kind == NULL) {
            RhRomFile *rom = rh_rom_file_new();
            rom->filename = g_strdup(stored);
            rom->has_size = TRUE;
            rom->size = (gint64)hash.size;
            rom->crc32 = g_strdup(crc);
            rom->md5 = g_strdup(hash.md5);
            rom->sha1 = g_strdup(hash.sha1);
            rom->sort = next_sort;
            rom->dat_id = dat_id;
            rom->dat_name = g_strdup(dat_name);
            int disc = 0;
            if (rh_str_parse_disc(stored, &disc) && disc > 0 && disc < 100)
                rom->disc_no = disc;
            roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
            g_ptr_array_add(roms, rom);
        } else {
            RhMediaFile *item = rh_media_file_new();
            item->kind = g_strdup(kind);
            item->filename = g_strdup(record);
            item->has_size = TRUE;
            item->size = (gint64)hash.size;
            item->crc32 = g_strdup(crc);
            item->sha1 = g_strdup(hash.sha1);
            item->sort = next_sort;
            media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
            g_ptr_array_add(media, item);
        }
        err = store_game_append_roms(store, game_id, roms, media);
        if (roms != NULL)
            g_ptr_array_unref(roms);
        if (media != NULL)
            g_ptr_array_unref(media);
        if (err == RH_OK && kind == NULL)
            refresh_existing_playlists(store, library_root, game);
    }

    if (err == RH_OK && out != NULL) {
        out->target_path = g_strdup(target);
        out->size = (gint64)hash.size;
        out->replaced = FALSE;
        out->hash_changed = FALSE;
    }

done:
    g_free(target);
    g_free(record);
    g_free(dat_name);
    g_free(name);
    rh_game_free(game);
    return err;
}

RhErr rh_manage_rename_file(RhStore *store, const char *library_root,
                            const char *game_id, const char *kind,
                            const char *old_name, const char *new_name)
{
    if (store == NULL || library_root == NULL || game_id == NULL ||
        old_name == NULL || new_name == NULL)
        return RH_ERR_INVALID;
    if (kind != NULL && !rh_media_kind_valid(kind))
        return RH_ERR_INVALID;
    if (new_name[0] == '\0' || strcmp(new_name, ".") == 0 ||
        strcmp(new_name, "..") == 0 || strchr(new_name, '/') != NULL ||
        strchr(new_name, '\\') != NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;
    if (!path_is_relative_safe(game->dir_path)) {
        rh_game_free(game);
        return RH_ERR_INVALID;
    }

    gboolean found = FALSE;
    gchar *old_sha1 = find_old_sha1(store, game_id, kind, old_name, &found, &err);
    g_free(old_sha1);
    if (err != RH_OK || !found) {
        rh_game_free(game);
        return err != RH_OK ? err : RH_ERR_NOT_FOUND;
    }

    /* 媒体的目录前缀（如 "covers/"）保持不变，只允许改基本文件名。 */
    const char *slash = strrchr(old_name, '/');
    gchar *prefix = slash != NULL ? g_strndup(old_name, slash - old_name + 1)
                                  : g_strdup("");
    gchar *new_rel = g_strconcat(prefix, new_name, NULL);
    g_free(prefix);

    gchar *old_path = g_build_filename(library_root, game->dir_path, old_name, NULL);
    gchar *new_path = g_build_filename(library_root, game->dir_path, new_rel, NULL);

    if (!g_file_test(old_path, G_FILE_TEST_IS_REGULAR))
        err = RH_ERR_NOT_FOUND;
    else if (g_file_test(new_path, G_FILE_TEST_EXISTS))
        err = RH_ERR_EXISTS;
    else if (g_rename(old_path, new_path) != 0)
        err = RH_ERR_IO;

    if (err == RH_OK) {
        err = store_rename_file_row(store, game_id, kind, old_name, new_rel);
        if (err != RH_OK)
            g_rename(new_path, old_path); /* 回滚磁盘改名 */
    }

    /* ROM 改名后，游戏目录里已有的 m3u 仍指向旧名字，必须按新名字重写。 */
    if (err == RH_OK && kind == NULL)
        refresh_existing_playlists(store, library_root, game);

    g_free(old_path);
    g_free(new_path);
    g_free(new_rel);
    rh_game_free(game);
    return err;
}

static gint compare_disc(gconstpointer a, gconstpointer b)
{
    const RhRomFile *ra = *(const RhRomFile *const *)a;
    const RhRomFile *rb = *(const RhRomFile *const *)b;
    if (ra->disc_no != rb->disc_no)
        return ra->disc_no < rb->disc_no ? -1 : 1;
    return g_strcmp0(ra->filename, rb->filename);
}

RhErr rh_manage_renumber_discs(RhStore *store, const char *id)
{
    if (store == NULL || id == NULL)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, id, &err);
    if (err != RH_OK) {
        g_ptr_array_unref(roms);
        return err;
    }

    GPtrArray *discs = g_ptr_array_new();
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        if (rom->disc_no > 0)
            g_ptr_array_add(discs, rom);
    }
    g_ptr_array_sort(discs, compare_disc);

    for (guint i = 0; i < discs->len; i++) {
        RhRomFile *rom = g_ptr_array_index(discs, i);
        int disc_no = (int)i + 1;
        if (rom->disc_no != disc_no) {
            err = store_rom_set_disc(store, id, rom->filename, disc_no);
            if (err != RH_OK)
                break;
        }
    }
    gboolean multi = discs->len >= 2;
    g_ptr_array_unref(discs);
    g_ptr_array_unref(roms);

    if (err != RH_OK)
        return err;

    RhGame *game = store_game_get(store, id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;

    if (game->is_multi_disc != multi) {
        game->is_multi_disc = multi;
        err = store_game_update(store, game);
    }
    rh_game_free(game);
    return err;
}

RhErr rh_manage_set_patch_type(RhStore *store, const char *id, const char *patch_type)
{
    if (store == NULL || id == NULL)
        return RH_ERR_INVALID;
    const char *type = patch_type != NULL ? patch_type : "";
    if (strcmp(type, "") != 0 && strcmp(type, "generic") != 0 &&
        strcmp(type, "platform") != 0 && strcmp(type, "mixed") != 0)
        return RH_ERR_INVALID;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, id, &err);
    if (err != RH_OK)
        return err;
    if (game == NULL)
        return RH_ERR_NOT_FOUND;

    g_free(game->patch_type);
    game->patch_type = g_strdup(type);
    err = store_game_update(store, game);
    rh_game_free(game);
    return err;
}

RhErr rh_manage_stats(RhStore *store, RhLibStats *out, RhErr *out_err)
{
    return store_stats(store, out, out_err);
}

GPtrArray *rh_manage_stats_by_platform(RhStore *store, RhErr *out_err)
{
    return store_stats_by_platform(store, out_err);
}

void rh_integrity_issue_free(RhIntegrityIssue *issue)
{
    if (issue == NULL)
        return;
    g_free(issue->game_id);
    g_free(issue->path);
    g_free(issue);
}

RhIntegrityReport *rh_integrity_report_new(void)
{
    RhIntegrityReport *report = g_new0(RhIntegrityReport, 1);
    report->issues = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_integrity_issue_free);
    return report;
}

void rh_integrity_report_free(RhIntegrityReport *report)
{
    if (report == NULL)
        return;
    g_ptr_array_unref(report->issues);
    g_free(report);
}

static void add_issue(RhIntegrityReport *report, const char *game_id,
                      const char *path, RhIntegrityKind kind,
                      gint64 expected, gint64 actual)
{
    RhIntegrityIssue *issue = g_new0(RhIntegrityIssue, 1);
    issue->game_id = g_strdup(game_id);
    issue->path = g_strdup(path);
    issue->kind = kind;
    issue->expected = expected;
    issue->actual = actual;
    g_ptr_array_add(report->issues, issue);
}

RhErr rh_manage_integrity(RhStore *store, const char *library_root,
                          RhIntegrityReport *out, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL || library_root == NULL || out == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return RH_ERR_INVALID;
    }

    RhGameFilter filter;
    memset(&filter, 0, sizeof filter);
    filter.limit = -1;
    filter.multi = 0;
    filter.has_patch = 0;

    RhErr err = RH_OK;
    GPtrArray *games = store_games_list(store, &filter, &err);
    if (err != RH_OK) {
        g_ptr_array_unref(games);
        if (out_err != NULL)
            *out_err = err;
        return err;
    }

    for (guint i = 0; i < games->len; i++) {
        RhGame *game = g_ptr_array_index(games, i);
        out->games_checked++;

        if (!path_is_relative_safe(game->dir_path)) {
            add_issue(out, game->id, game->dir_path, RH_INTEGRITY_MISSING_DIR,
                      0, 0);
            continue;
        }

        gchar *dir = g_build_filename(library_root, game->dir_path, NULL);
        if (!g_file_test(dir, G_FILE_TEST_IS_DIR)) {
            add_issue(out, game->id, game->dir_path, RH_INTEGRITY_MISSING_DIR,
                      0, 0);
            g_free(dir);
            continue;
        }

        GPtrArray *roms = store_roms_for_game(store, game->id, &err);
        if (err != RH_OK) {
            g_free(dir);
            break;
        }
        for (guint r = 0; r < roms->len; r++) {
            RhRomFile *rom = g_ptr_array_index(roms, r);
            out->roms_checked++;

            gchar *file = g_build_filename(dir, rom->filename, NULL);
            gchar *rel = g_build_filename(game->dir_path, rom->filename, NULL);
            GStatBuf st;
            if (g_stat(file, &st) != 0) {
                add_issue(out, game->id, rel, RH_INTEGRITY_MISSING_ROM, 0, 0);
            } else if (rom->has_size && (gint64)st.st_size != rom->size) {
                add_issue(out, game->id, rel, RH_INTEGRITY_SIZE_MISMATCH,
                          rom->size, (gint64)st.st_size);
            }
            g_free(file);
            g_free(rel);
        }
        g_ptr_array_unref(roms);

        GPtrArray *media = store_media_for_game(store, game->id, NULL, &err);
        if (err != RH_OK) {
            g_free(dir);
            break;
        }
        for (guint m = 0; m < media->len; m++) {
            RhMediaFile *item = g_ptr_array_index(media, m);
            out->media_checked++;

            gchar *file = g_build_filename(dir, item->filename, NULL);
            gchar *rel = g_build_filename(game->dir_path, item->filename, NULL);
            GStatBuf st;
            if (g_stat(file, &st) != 0) {
                add_issue(out, game->id, rel, RH_INTEGRITY_MISSING_MEDIA, 0, 0);
            } else if (item->has_size && (gint64)st.st_size != item->size) {
                add_issue(out, game->id, rel, RH_INTEGRITY_SIZE_MISMATCH,
                          item->size, (gint64)st.st_size);
            }
            g_free(file);
            g_free(rel);
        }
        g_ptr_array_unref(media);
        g_free(dir);
    }

    g_ptr_array_unref(games);
    if (out_err != NULL)
        *out_err = err;
    return err;
}
