#include <glib.h>
#include <glib/gstdio.h>

#include "manage.h"
#include "rh-test-main.h"
#include "store.h"

static RhStore *open_temp_store(gchar **out_dir, gchar **out_path)
{
    gchar *dir = g_dir_make_tmp("romham-manage-XXXXXX", NULL);
    g_assert_nonnull(dir);
    gchar *path = g_build_filename(dir, "romhamster.db", NULL);
    RhErr err = RH_ERR_INVALID;
    RhStore *store = store_open(path, &err);
    g_assert_cmpint(err, ==, RH_OK);
    *out_dir = dir;
    *out_path = path;
    return store;
}

static void close_temp_store(RhStore *store, gchar *dir, gchar *path)
{
    store_close(store);
    g_remove(path);
    gchar *wal = g_strconcat(path, "-wal", NULL);
    gchar *shm = g_strconcat(path, "-shm", NULL);
    g_remove(wal);
    g_remove(shm);
    g_free(wal);
    g_free(shm);
    g_rmdir(dir);
    g_free(path);
    g_free(dir);
}

static void insert_simple(RhStore *store, const char *id, const char *name,
                          int disc1, int disc2)
{
    RhGame *game = rh_game_new();
    game->id = g_strdup(id);
    game->platform = g_strdup("gb");
    game->name = g_strdup(name);
    game->game_main_name = g_strdup(name);
    game->dir_path = g_strdup_printf("gb/%s", name);

    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    RhRomFile *rom = rh_rom_file_new();
    rom->filename = g_strdup_printf("%s.gb", name);
    rom->has_size = TRUE;
    rom->size = 4;
    rom->disc_no = disc1;
    g_ptr_array_add(roms, rom);
    if (disc2 > 0) {
        RhRomFile *second = rh_rom_file_new();
        second->filename = g_strdup_printf("%s (Disc 2).gb", name);
        second->has_size = TRUE;
        second->size = 4;
        second->disc_no = disc2;
        g_ptr_array_add(roms, second);
    }
    g_assert_cmpint(store_game_insert(store, game, roms, NULL, NULL), ==, RH_OK);
    g_ptr_array_unref(roms);
}

static void test_edit_and_patch(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    insert_simple(store, "c0000001", "Tetris", 0, 0);

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, "c0000001", &err);
    g_free(game->name);
    game->name = g_strdup("Tetris DX");
    g_assert_cmpint(rh_manage_update(store, game), ==, RH_OK);
    rh_game_free(game);

    game = store_game_get(store, "c0000001", &err);
    g_assert_cmpstr(game->name, ==, "Tetris DX");
    rh_game_free(game);

    RhGame *missing = rh_game_new();
    missing->id = g_strdup("nope0000");
    g_assert_cmpint(rh_manage_update(store, missing), ==, RH_ERR_NOT_FOUND);
    rh_game_free(missing);

    g_assert_cmpint(rh_manage_set_patch_type(store, "c0000001", "bogus"),
                    ==, RH_ERR_INVALID);
    g_assert_cmpint(rh_manage_set_patch_type(store, "c0000001", "mixed"), ==, RH_OK);
    game = store_game_get(store, "c0000001", &err);
    g_assert_cmpstr(game->patch_type, ==, "mixed");
    rh_game_free(game);

    close_temp_store(store, dir, path);
}

static void test_renumber_discs(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    insert_simple(store, "c0000002", "Chrono", 5, 9);

    RhErr err = RH_OK;
    g_assert_cmpint(rh_manage_renumber_discs(store, "c0000002"), ==, RH_OK);

    RhGame *game = store_game_get(store, "c0000002", &err);
    g_assert_true(game->is_multi_disc);
    rh_game_free(game);

    GPtrArray *roms = store_roms_for_game(store, "c0000002", &err);
    g_assert_cmpuint(roms->len, ==, 2);
    int disc_a = 0, disc_b = 0;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *r = g_ptr_array_index(roms, i);
        if (g_strcmp0(r->filename, "Chrono.gb") == 0)
            disc_a = r->disc_no;
        else if (g_strcmp0(r->filename, "Chrono (Disc 2).gb") == 0)
            disc_b = r->disc_no;
    }
    g_assert_cmpint(disc_a, ==, 1);
    g_assert_cmpint(disc_b, ==, 2);
    g_ptr_array_unref(roms);

    insert_simple(store, "c0000003", "Single", 0, 0);
    g_assert_cmpint(rh_manage_renumber_discs(store, "c0000003"), ==, RH_OK);
    game = store_game_get(store, "c0000003", &err);
    g_assert_false(game->is_multi_disc);
    rh_game_free(game);

    close_temp_store(store, dir, path);
}

static void test_stats(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    insert_simple(store, "c0000004", "Multi", 1, 2);
    insert_simple(store, "c0000005", "Solo", 0, 0);

    RhLibStats stats;
    RhErr err = RH_OK;
    g_assert_cmpint(rh_manage_stats(store, &stats, &err), ==, RH_OK);
    g_assert_cmpint(stats.games, ==, 2);
    g_assert_cmpint(stats.roms, ==, 3);
    g_assert_cmpint(stats.rom_bytes, ==, 12);
    g_assert_cmpint(stats.multi_disc, ==, 0); /* is_multi_disc 未手动置位 */

    GPtrArray *by_platform = rh_manage_stats_by_platform(store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(by_platform->len, ==, 1);
    RhPlatformStats *p = g_ptr_array_index(by_platform, 0);
    g_assert_cmpstr(p->platform, ==, "gb");
    g_assert_cmpint(p->games, ==, 2);
    g_ptr_array_unref(by_platform);

    close_temp_store(store, dir, path);
}

static void test_integrity_and_delete(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);

    gchar *root = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    g_assert_nonnull(root);
    gchar *game_dir = g_build_filename(root, "gb", "Tetris", NULL);
    g_assert_cmpint(g_mkdir_with_parents(game_dir, 0755), ==, 0);

    RhGame *game = rh_game_new();
    game->id = g_strdup("c0000006");
    game->platform = g_strdup("gb");
    game->name = g_strdup("Tetris");
    game->game_main_name = g_strdup("Tetris");
    game->dir_path = g_strdup("gb/Tetris");

    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    RhRomFile *ok = rh_rom_file_new();
    ok->filename = g_strdup("Tetris.gb");
    ok->has_size = TRUE;
    ok->size = 4;
    g_ptr_array_add(roms, ok);
    RhRomFile *missing = rh_rom_file_new();
    missing->filename = g_strdup("missing.gb");
    missing->has_size = TRUE;
    missing->size = 4;
    g_ptr_array_add(roms, missing);

    GPtrArray *media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    RhMediaFile *cover = rh_media_file_new();
    cover->kind = g_strdup("covers");
    cover->filename = g_strdup("covers/Tetris.png");
    cover->has_size = TRUE;
    cover->size = 8;
    g_ptr_array_add(media, cover);

    g_assert_cmpint(store_game_insert(store, game, roms, media, NULL), ==, RH_OK);
    g_ptr_array_unref(roms);
    g_ptr_array_unref(media);

    gchar *file = g_build_filename(game_dir, "Tetris.gb", NULL);
    g_assert_true(g_file_set_contents(file, "ABCD", 4, NULL));
    g_free(file);

    insert_simple(store, "c0000007", "Ghost", 0, 0); /* 目录不存在 */

    RhIntegrityReport *report = rh_integrity_report_new();
    RhErr err = RH_OK;
    g_assert_cmpint(rh_manage_integrity(store, root, report, &err), ==, RH_OK);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpint(report->games_checked, ==, 2);
    g_assert_cmpint(report->roms_checked, ==, 2);
    g_assert_cmpint(report->media_checked, ==, 1);

    gboolean saw_missing_rom = FALSE;
    gboolean saw_missing_dir = FALSE;
    gboolean saw_missing_media = FALSE;
    for (guint i = 0; i < report->issues->len; i++) {
        RhIntegrityIssue *issue = g_ptr_array_index(report->issues, i);
        if (issue->kind == RH_INTEGRITY_MISSING_ROM)
            saw_missing_rom = TRUE;
        if (issue->kind == RH_INTEGRITY_MISSING_DIR)
            saw_missing_dir = TRUE;
        if (issue->kind == RH_INTEGRITY_MISSING_MEDIA)
            saw_missing_media = TRUE;
    }
    g_assert_true(saw_missing_rom);
    g_assert_true(saw_missing_dir);
    g_assert_true(saw_missing_media);
    rh_integrity_report_free(report);

    g_assert_cmpint(rh_manage_delete(store, "c0000006", root, TRUE), ==, RH_OK);
    g_assert_false(g_file_test(game_dir, G_FILE_TEST_EXISTS));
    g_assert_null(store_game_get(store, "c0000006", &err));
    g_assert_cmpint(rh_manage_delete(store, "nope0000", root, FALSE),
                    ==, RH_ERR_NOT_FOUND);

    g_free(game_dir);
    g_rmdir(root);
    g_free(root);
    close_temp_store(store, dir, path);
}

/* 在 root 下创建 gb/Tetris 游戏，含 1 个 ROM 记录与 1 个封面记录。 */
static void setup_file_game(RhStore *store, const char *root, gchar **out_dir)
{
    gchar *game_dir = g_build_filename(root, "gb", "Tetris", NULL);
    g_assert_cmpint(g_mkdir_with_parents(game_dir, 0755), ==, 0);

    RhGame *game = rh_game_new();
    game->id = g_strdup("f0000001");
    game->platform = g_strdup("gb");
    game->name = g_strdup("Tetris");
    game->game_main_name = g_strdup("Tetris");
    game->dir_path = g_strdup("gb/Tetris");

    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    RhRomFile *rom = rh_rom_file_new();
    rom->filename = g_strdup("Tetris.gb");
    rom->has_size = TRUE;
    rom->size = 4;
    rom->sha1 = g_strdup("old-sha1");
    g_ptr_array_add(roms, rom);
    RhRomFile *lost = rh_rom_file_new();
    lost->filename = g_strdup("lost.gb");
    lost->has_size = TRUE;
    lost->size = 4;
    g_ptr_array_add(roms, lost);

    GPtrArray *media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    RhMediaFile *cover = rh_media_file_new();
    cover->kind = g_strdup("covers");
    cover->filename = g_strdup("covers/Tetris.png");
    cover->has_size = TRUE;
    cover->size = 3;
    g_ptr_array_add(media, cover);

    g_assert_cmpint(store_game_insert(store, game, roms, media, NULL), ==, RH_OK);
    g_ptr_array_unref(roms);
    g_ptr_array_unref(media);

    gchar *rom_path = g_build_filename(game_dir, "Tetris.gb", NULL);
    g_assert_true(g_file_set_contents(rom_path, "ABCD", 4, NULL));
    g_free(rom_path);
    *out_dir = game_dir;
}

static void write_source(const char *root, const char *name, const char *text)
{
    gchar *path = g_build_filename(root, name, NULL);
    g_assert_true(g_file_set_contents(path, text, -1, NULL));
    g_free(path);
}

static void test_install_file(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    gchar *root = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    gchar *game_dir = NULL;
    setup_file_game(store, root, &game_dir);
    write_source(root, "source.gb", "NEWDATA");
    write_source(root, "source.nes", "NEWDATA");
    write_source(root, "v2.gb", "V2");
    /* 中文源文件名：验证 Windows 下 UTF-8 路径复制内容不丢字节。 */
    write_source(root, "封面 龙.png", "PNGDATA");

    gchar *source = g_build_filename(root, "source.gb", NULL);
    gchar *target = g_build_filename(game_dir, "lost.gb", NULL);
    RhManageFileResult result = {0};

    /* 扩展名不匹配：只做类型检查，拒绝导入。 */
    gchar *wrong = g_build_filename(root, "source.nes", NULL);
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", NULL,
                                           "lost.gb", wrong, FALSE, &result),
                    ==, RH_ERR_INVALID);

    /* 缺失补入：落到记录对应的位置，回写大小与哈希。 */
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", NULL,
                                           "lost.gb", source, FALSE, &result),
                    ==, RH_OK);
    g_assert_false(result.replaced);
    g_assert_false(result.hash_changed); /* 原记录无 sha1 */
    g_assert_cmpint(result.size, ==, 7);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(target, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "NEWDATA");
    g_free(content);
    rh_manage_file_result_clear(&result);

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, "f0000001", &err);
    gboolean checked = FALSE;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        if (g_strcmp0(rom->filename, "lost.gb") == 0) {
            g_assert_cmpint(rom->size, ==, 7);
            g_assert_nonnull(rom->sha1);
            g_assert_nonnull(rom->md5);
            g_assert_nonnull(rom->crc32);
            checked = TRUE;
        }
    }
    g_assert_true(checked);
    g_ptr_array_unref(roms);

    /* 已存在且不允许覆盖。 */
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", NULL,
                                           "lost.gb", source, FALSE, &result),
                    ==, RH_ERR_EXISTS);

    /* 替换：允许哈希不同，但标记 hash_changed。 */
    gchar *v2 = g_build_filename(root, "v2.gb", NULL);
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", NULL,
                                           "Tetris.gb", v2, TRUE, &result),
                    ==, RH_OK);
    g_assert_true(result.replaced);
    g_assert_true(result.hash_changed); /* 原 sha1 = "old-sha1" */
    rh_manage_file_result_clear(&result);

    /* 媒体补入：自动创建 covers 子目录。 */
    gchar *cover_src = g_build_filename(root, "封面 龙.png", NULL);
    gchar *cover_dst = g_build_filename(game_dir, "covers", "Tetris.png", NULL);
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", "covers",
                                           "covers/Tetris.png", cover_src,
                                           FALSE, &result),
                    ==, RH_OK);
    g_assert_true(g_file_test(cover_dst, G_FILE_TEST_IS_REGULAR));
    gchar *cover_data = NULL;
    gsize cover_len = 0;
    g_assert_true(g_file_get_contents(cover_dst, &cover_data, &cover_len, NULL));
    g_assert_cmpuint(cover_len, ==, 7);
    g_assert_cmpmem(cover_data, cover_len, "PNGDATA", 7);
    g_free(cover_data);
    rh_manage_file_result_clear(&result);

    /* 未登记的槽位不能补入。 */
    g_assert_cmpint(rh_manage_install_file(store, root, "f0000001", NULL,
                                           "ghost.gb", source, FALSE, &result),
                    ==, RH_ERR_NOT_FOUND);

    g_free(cover_dst);
    g_free(cover_src);
    g_free(v2);
    g_free(wrong);
    g_free(target);
    g_free(source);
    close_temp_store(store, dir, path);
}

static void test_rename_file(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    gchar *root = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    gchar *game_dir = NULL;
    setup_file_game(store, root, &game_dir);

    /* 游戏目录已有 m3u：改扩展名后要按新名字重写。 */
    gchar *m3u = g_build_filename(game_dir, "Tetris.m3u", NULL);
    g_assert_true(g_file_set_contents(m3u, "Tetris.gb\nlost.gb\n", -1, NULL));

    /* 改扩展名允许（GUI 会先警示），磁盘、记录与 m3u 同步。 */
    g_assert_cmpint(rh_manage_rename_file(store, root, "f0000001", NULL,
                                          "Tetris.gb", "Tetris.nes"),
                    ==, RH_OK);
    gchar *nes_path = g_build_filename(game_dir, "Tetris.nes", NULL);
    g_assert_true(g_file_test(nes_path, G_FILE_TEST_IS_REGULAR));
    gchar *m3u_text = NULL;
    g_assert_true(g_file_get_contents(m3u, &m3u_text, NULL, NULL));
    g_assert_cmpstr(m3u_text, ==, "Tetris.nes\nlost.gb\n");
    g_free(m3u_text);

    /* 正常改名：磁盘与库记录同步。 */
    g_assert_cmpint(rh_manage_rename_file(store, root, "f0000001", NULL,
                                          "Tetris.nes", "Tetris DX.gb"),
                    ==, RH_OK);
    gchar *old_path = g_build_filename(game_dir, "Tetris.nes", NULL);
    gchar *new_path = g_build_filename(game_dir, "Tetris DX.gb", NULL);
    g_assert_false(g_file_test(old_path, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(new_path, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_get_contents(m3u, &m3u_text, NULL, NULL));
    g_assert_cmpstr(m3u_text, ==, "Tetris DX.gb\nlost.gb\n");
    g_free(m3u_text);

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, "f0000001", &err);
    gboolean found = FALSE;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        if (g_strcmp0(rom->filename, "Tetris DX.gb") == 0)
            found = TRUE;
        g_assert_cmpstr(rom->filename, !=, "Tetris.gb");
    }
    g_assert_true(found);
    g_ptr_array_unref(roms);

    /* 重名冲突。 */
    g_assert_cmpint(rh_manage_rename_file(store, root, "f0000001", NULL,
                                          "Tetris DX.gb", "lost.gb"),
                    ==, RH_ERR_EXISTS);

    /* 磁盘文件缺失时报 NOT_FOUND。 */
    g_assert_cmpint(rh_manage_rename_file(store, root, "f0000001", NULL,
                                          "lost.gb", "other.gb"),
                    ==, RH_ERR_NOT_FOUND);

    /* 媒体：只改基本文件名，covers/ 前缀保留。 */
    gchar *cover = g_build_filename(game_dir, "covers", "Tetris.png", NULL);
    gchar *cover_parent = g_path_get_dirname(cover);
    g_assert_cmpint(g_mkdir_with_parents(cover_parent, 0755), ==, 0);
    g_free(cover_parent);
    g_assert_true(g_file_set_contents(cover, "PNG", 3, NULL));
    g_assert_cmpint(rh_manage_rename_file(store, root, "f0000001", "covers",
                                          "covers/Tetris.png", "Front.png"),
                    ==, RH_OK);
    gchar *front = g_build_filename(game_dir, "covers", "Front.png", NULL);
    g_assert_true(g_file_test(front, G_FILE_TEST_IS_REGULAR));

    GPtrArray *media = store_media_for_game(store, "f0000001", "covers", &err);
    g_assert_cmpuint(media->len, ==, 1);
    RhMediaFile *item = g_ptr_array_index(media, 0);
    g_assert_cmpstr(item->filename, ==, "covers/Front.png");
    g_ptr_array_unref(media);

    g_free(front);
    g_free(cover);
    g_free(m3u);
    g_free(nes_path);
    g_free(new_path);
    g_free(old_path);
    close_temp_store(store, dir, path);
}

/* 未选中任何行时“补入”走追加：该分页原本没有这个文件，新增一条记录。 */
static void test_add_file(void)
{
    gchar *dir = NULL, *path = NULL;
    RhStore *store = open_temp_store(&dir, &path);
    gchar *root = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    gchar *game_dir = NULL;
    setup_file_game(store, root, &game_dir);

    write_source(root, "Extra Disc 2.gb", "DISC2");
    write_source(root, "新封面.png", "NEWPNG");

    /* 游戏目录已有 m3u：新增碟后应自动重写，包含全部 ROM。 */
    gchar *m3u = g_build_filename(game_dir, "Tetris.m3u", NULL);
    g_assert_true(g_file_set_contents(m3u, "Tetris.gb\n", -1, NULL));

    gchar *rom_src = g_build_filename(root, "Extra Disc 2.gb", NULL);
    RhManageFileResult result = {0};
    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", NULL,
                                       rom_src, &result),
                    ==, RH_OK);
    g_assert_false(result.replaced);
    g_assert_cmpint(result.size, ==, 5);
    gchar *rom_dst = g_build_filename(game_dir, "Extra Disc 2.gb", NULL);
    g_assert_true(g_file_test(rom_dst, G_FILE_TEST_IS_REGULAR));
    rh_manage_file_result_clear(&result);

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, "f0000001", &err);
    g_assert_cmpuint(roms->len, ==, 3);
    gboolean found = FALSE;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        if (g_strcmp0(rom->filename, "Extra Disc 2.gb") == 0) {
            g_assert_cmpint(rom->size, ==, 5);
            g_assert_nonnull(rom->sha1);
            g_assert_cmpint(rom->sort, ==, 2);
            found = TRUE;
        }
    }
    g_assert_true(found);
    g_ptr_array_unref(roms);

    gchar *m3u_text = NULL;
    g_assert_true(g_file_get_contents(m3u, &m3u_text, NULL, NULL));
    g_assert_cmpstr(m3u_text, ==, "Tetris.gb\nlost.gb\nExtra Disc 2.gb\n");
    g_free(m3u_text);

    /* 同名文件再次追加按导入共存规则编号为 “ (2)”，不覆盖也不报错。 */
    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", NULL,
                                       rom_src, &result),
                    ==, RH_OK);
    gchar *dup_dst = g_build_filename(game_dir, "Extra Disc 2 (2).gb", NULL);
    g_assert_true(g_file_test(dup_dst, G_FILE_TEST_IS_REGULAR));
    g_free(dup_dst);
    rh_manage_file_result_clear(&result);
    roms = store_roms_for_game(store, "f0000001", &err);
    g_assert_cmpuint(roms->len, ==, 4);
    gboolean dup_found = FALSE;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        if (g_strcmp0(rom->filename, "Extra Disc 2 (2).gb") == 0)
            dup_found = TRUE;
    }
    g_assert_true(dup_found);
    g_ptr_array_unref(roms);

    /* 媒体分页沿用导入命名：<主 ROM 主干><源扩展名>，重名按 “-1”“-2” 编号。
     * 该游戏主 ROM 是 Tetris.gb，已有记录 covers/Tetris.png，因此新封面落到
     * covers/Tetris-1.png，再加一张是 covers/Tetris-2.png。 */
    gchar *cover_src = g_build_filename(root, "新封面.png", NULL);
    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", "covers",
                                       cover_src, &result),
                    ==, RH_OK);
    gchar *cover_dst = g_build_filename(game_dir, "covers", "Tetris-1.png", NULL);
    g_assert_true(g_file_test(cover_dst, G_FILE_TEST_IS_REGULAR));
    rh_manage_file_result_clear(&result);

    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", "covers",
                                       cover_src, &result),
                    ==, RH_OK);
    gchar *cover_dst2 = g_build_filename(game_dir, "covers", "Tetris-2.png", NULL);
    g_assert_true(g_file_test(cover_dst2, G_FILE_TEST_IS_REGULAR));
    rh_manage_file_result_clear(&result);

    GPtrArray *media = store_media_for_game(store, "f0000001", "covers", &err);
    g_assert_cmpuint(media->len, ==, 3);
    gboolean media_found = FALSE;
    for (guint i = 0; i < media->len; i++) {
        RhMediaFile *item = g_ptr_array_index(media, i);
        if (g_strcmp0(item->filename, "covers/Tetris-1.png") == 0) {
            g_assert_cmpint(item->size, ==, 6);
            media_found = TRUE;
        }
        g_assert_cmpstr(item->filename, !=, "covers/新封面.png");
    }
    g_assert_true(media_found);
    g_ptr_array_unref(media);

    /* 补丁保留源文件名（与导入 patcher/ 落盘一致），不改成主 ROM 名。 */
    write_source(root, "translation.ips", "PATCH");
    gchar *patch_src = g_build_filename(root, "translation.ips", NULL);
    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", "patcher",
                                       patch_src, &result),
                    ==, RH_OK);
    gchar *patch_dst =
        g_build_filename(game_dir, "patcher", "translation.ips", NULL);
    g_assert_true(g_file_test(patch_dst, G_FILE_TEST_IS_REGULAR));
    rh_manage_file_result_clear(&result);

    /* 非普通文件被拒绝。 */
    gchar *missing = g_build_filename(root, "no-such-file.gb", NULL);
    g_assert_cmpint(rh_manage_add_file(store, root, "f0000001", NULL,
                                       missing, &result),
                    ==, RH_ERR_INVALID);

    g_free(missing);
    g_free(patch_dst);
    g_free(patch_src);
    g_free(cover_dst2);
    g_free(cover_dst);
    g_free(cover_src);
    g_free(rom_dst);
    g_free(rom_src);
    g_free(m3u);
    close_temp_store(store, dir, path);
}

int main(int argc, char **argv)
{
    rh_test_init(&argc, &argv);
    g_test_add_func("/manage/edit-and-patch", test_edit_and_patch);
    g_test_add_func("/manage/renumber-discs", test_renumber_discs);
    g_test_add_func("/manage/stats", test_stats);
    g_test_add_func("/manage/integrity-and-delete", test_integrity_and_delete);
    g_test_add_func("/manage/install-file", test_install_file);
    g_test_add_func("/manage/rename-file", test_rename_file);
    g_test_add_func("/manage/add-file", test_add_file);
    return g_test_run();
}
