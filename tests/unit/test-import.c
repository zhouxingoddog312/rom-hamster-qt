#include <archive.h>
#include <archive_entry.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <string.h>

#include "dat.h"
#include "import.h"
#include "rh-hash.h"
#include "rh-records.h"
#include "rh-test-main.h"
#include "store.h"
#include "trash.h"

#define DATA_FILE RH_TEST_DATA_DIR "/platforms.conf"

static RhPlatformRules *load(void)
{
    RhErr err = RH_ERR_INVALID;
    RhPlatformRules *rules = rh_platform_rules_load(DATA_FILE, &err, NULL);
    g_assert_cmpint(err, ==, RH_OK);
    return rules;
}

static void touch(const char *dir, const char *name)
{
    gchar *path = g_build_filename(dir, name, NULL);
    gchar *parent = g_path_get_dirname(path);
    g_mkdir_with_parents(parent, 0755);
    g_assert_true(g_file_set_contents(path, "x", -1, NULL));
    g_free(parent);
    g_free(path);
}

static RhImportPlanEntry *find(RhImportPlan *plan, const char *name)
{
    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, i);
        if (g_strcmp0(entry->name, name) == 0)
            return entry;
    }
    return NULL;
}

static void test_plan_scan(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-import-XXXXXX", NULL);

    gchar *gb = g_build_filename(root, "gb", NULL);
    touch(gb, "Tetris (World).gb");
    touch(gb, "translation.ips");
    touch(gb, "covers/Tetris.png");
    g_free(gb);

    gchar *snes = g_build_filename(root, "snes", NULL);
    touch(snes, "Super Metroid.sfc");
    touch(snes, "notes.xyz");
    g_free(snes);

    touch(root, "collection.zip");
    /* 多层目录：ROM 在 子目录/游戏名/ 下，必须递归发现。 */
    touch(root, "gb/Nested Game/Nested Game.gb");

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 4);
    g_assert_cmpuint(plan->files_scanned, ==, 7);
    g_assert_cmpuint(plan->skipped_unknown, ==, 1);
    g_assert_cmpuint(plan->pending_attachments, ==, 0);

    RhImportPlanEntry *gb_entry = find(plan, "gb");
    g_assert_nonnull(gb_entry);
    g_assert_cmpstr(gb_entry->platform, ==, "gb");
    g_assert_cmpstr(gb_entry->game_dir, ==, "gb/gb");
    g_assert_false(gb_entry->ambiguous);
    g_assert_false(gb_entry->target_exists);
    g_assert_cmpuint(gb_entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(gb_entry->roms, 0), ==, "Tetris (World).gb");
    g_assert_cmpuint(gb_entry->patches->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(gb_entry->patches, 0), ==, "translation.ips");
    g_assert_cmpuint(gb_entry->media->len, ==, 1);
    RhImportMediaFile *media = g_ptr_array_index(gb_entry->media, 0);
    g_assert_cmpstr(media->kind, ==, "covers");
    g_assert_cmpstr(media->filename, ==, "covers/Tetris.png");

    /* snes/ 里没有补丁与媒体，按“一个文件一条游戏”处理，条目名取文件主名 */
    RhImportPlanEntry *snes_entry = find(plan, "Super Metroid");
    g_assert_nonnull(snes_entry);
    g_assert_cmpstr(snes_entry->platform, ==, "snes");
    g_assert_cmpuint(snes_entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(snes_entry->roms, 0), ==,
                    "snes/Super Metroid.sfc");

    RhImportPlanEntry *nested = find(plan, "Nested Game");
    g_assert_nonnull(nested);
    g_assert_cmpstr(nested->platform, ==, "gb");
    g_assert_cmpstr(nested->game_dir, ==, "gb/Nested Game");
    g_assert_cmpuint(nested->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(nested->roms, 0), ==,
                    "gb/Nested Game/Nested Game.gb");

    RhImportPlanEntry *zip_entry = find(plan, "collection");
    g_assert_nonnull(zip_entry);
    g_assert_null(zip_entry->platform);
    g_assert_true(zip_entry->ambiguous);
    g_assert_cmpuint(zip_entry->roms->len, ==, 1);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);

    /* 清理 */
    gchar *paths[] = {
        g_build_filename(root, "gb", "Tetris (World).gb", NULL),
        g_build_filename(root, "gb", "translation.ips", NULL),
        g_build_filename(root, "gb", "covers", "Tetris.png", NULL),
        g_build_filename(root, "snes", "Super Metroid.sfc", NULL),
        g_build_filename(root, "snes", "notes.xyz", NULL),
        g_build_filename(root, "collection.zip", NULL),
        g_build_filename(root, "gb", "Nested Game", "Nested Game.gb", NULL),
    };
    for (gsize i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_remove(paths[i]);
        g_free(paths[i]);
    }
    gchar *dirs[] = {
        g_build_filename(root, "gb", "covers", NULL),
        g_build_filename(root, "gb", "Nested Game", NULL),
        g_build_filename(root, "gb", NULL),
        g_build_filename(root, "snes", NULL),
    };
    for (gsize i = 0; i < G_N_ELEMENTS(dirs); i++) {
        g_rmdir(dirs[i]);
        g_free(dirs[i]);
    }
    g_rmdir(root);
    g_free(root);
}

static void test_plan_scan_files(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-files-XXXXXX", NULL);
    touch(root, "a.gb");
    touch(root, "b.gb");

    const char *names[] = {"b.gb"};
    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan_files(rules, root, names, 1, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);
    g_assert_cmpuint(plan->files_scanned, ==, 1);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpstr(entry->name, ==, "b");
    g_assert_cmpstr(entry->platform, ==, "gb");
    g_assert_cmpuint(entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(entry->roms, 0), ==, "b.gb");

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    gchar *a = g_build_filename(root, "a.gb", NULL);
    gchar *b = g_build_filename(root, "b.gb", NULL);
    g_remove(a);
    g_remove(b);
    g_rmdir(root);
    g_free(a);
    g_free(b);
    g_free(root);
}

/* 隐藏文件/目录（'.' 开头，含 .trash）在目录扫描时一律跳过。 */
static void test_plan_skips_hidden(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-hidden-XXXXXX", NULL);

    touch(root, ".DS_Store");
    touch(root, ".hidden.gb");
    touch(root, "gb/.trash/Tetris.gb");
    touch(root, "gb/Tetris.gb");
    touch(root, "gb/covers/.cache.png");
    touch(root, "gb/covers/Tetris.png");

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);
    g_assert_cmpuint(plan->files_scanned, ==, 2);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpstr(entry->name, ==, "gb");
    g_assert_cmpuint(entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(entry->roms, 0), ==, "Tetris.gb");
    g_assert_cmpuint(entry->media->len, ==, 1);
    RhImportMediaFile *media = g_ptr_array_index(entry->media, 0);
    g_assert_cmpstr(media->filename, ==, "covers/Tetris.png");

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);

    const gchar *files[] = {
        ".DS_Store", ".hidden.gb", "gb/.trash/Tetris.gb", "gb/Tetris.gb",
        "gb/covers/.cache.png", "gb/covers/Tetris.png",
    };
    for (gsize i = 0; i < G_N_ELEMENTS(files); i++) {
        gchar *path = g_build_filename(root, files[i], NULL);
        g_remove(path);
        g_free(path);
    }
    const gchar *dirs[] = {
        "gb/.trash", "gb/covers", "gb",
    };
    for (gsize i = 0; i < G_N_ELEMENTS(dirs); i++) {
        gchar *path = g_build_filename(root, dirs[i], NULL);
        g_rmdir(path);
        g_free(path);
    }
    g_rmdir(root);
    g_free(root);
}

static void test_plan_errors(void)
{
    RhPlatformRules *rules = load();
    RhErr err = RH_OK;

    RhImportPlan *none = rh_import_plan_scan(rules, "/nonexistent/roms", &err);
    g_assert_cmpint(err, ==, RH_ERR_IO);
    g_assert_cmpuint(none->entries->len, ==, 0);
    rh_import_plan_free(none);

    RhImportPlan *invalid = rh_import_plan_scan(NULL, "/tmp", &err);
    g_assert_cmpint(err, ==, RH_ERR_INVALID);
    rh_import_plan_free(invalid);

    gchar *empty_root = g_dir_make_tmp("romham-import-empty-XXXXXX", NULL);
    RhImportPlan *empty = rh_import_plan_scan(rules, empty_root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(empty->entries->len, ==, 0);
    g_assert_cmpuint(empty->files_scanned, ==, 0);
    rh_import_plan_free(empty);
    g_rmdir(empty_root);
    g_free(empty_root);

    rh_platform_rules_free(rules);
}

/* GBK 字节的磁盘文件名：显示要正确，但定位必须仍走原始字节。 */
#ifndef _WIN32
static void test_gbk_filename(void)
{
    static const gchar gbk_name[] = "\xD3\xCE\xCF\xB7.gb";

    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-import-XXXXXX", NULL);
    gchar *gb = g_build_filename(root, "gb", NULL);
    g_mkdir_with_parents(gb, 0755);

    gchar *raw_path = g_build_filename(gb, gbk_name, NULL);
    g_assert_true(g_file_set_contents(raw_path, "x", -1, NULL));

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->guessed_names, ==, 1);
    g_assert_cmpuint(plan->escaped_names, ==, 0);

    RhImportPlanEntry *entry = find(plan, "游戏");
    g_assert_nonnull(entry);
    g_assert_cmpuint(entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(entry->roms, 0), ==, "gb/游戏.gb");

    GBytes *raw = g_ptr_array_index(entry->roms_raw, 0);
    gsize len = 0;
    const gchar *data = g_bytes_get_data(raw, &len);
    /* 路径里多了 "gb/" 前缀，原始字节同样带前缀，才能真正定位 */
    g_assert_cmpuint(len, ==, sizeof gbk_name - 1 + 3);
    g_assert_cmpint(memcmp(data, "gb/", 3), ==, 0);
    g_assert_cmpint(memcmp(data + 3, gbk_name, sizeof gbk_name - 1), ==, 0);

    /* 用原始字节拼出来的路径必须真的能定位到文件 */
    gchar *raw_copy = g_strndup(data, len);
    gchar *located = g_build_filename(root, raw_copy, NULL);
    g_assert_true(g_file_test(located, G_FILE_TEST_IS_REGULAR));
    g_free(located);
    g_free(raw_copy);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    g_remove(raw_path);
    g_free(raw_path);
    g_rmdir(gb);
    g_rmdir(root);
    g_free(gb);
    g_free(root);
}

/* 完全非法字节：条目不能消失，显示为转义名，原始字节仍可定位。 */
static void test_invalid_filename(void)
{
    static const gchar bad_name[] = "\xFF\xFE.gb";

    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-import-XXXXXX", NULL);
    gchar *gb = g_build_filename(root, "gb", NULL);
    g_mkdir_with_parents(gb, 0755);

    gchar *raw_path = g_build_filename(gb, bad_name, NULL);
    g_assert_true(g_file_set_contents(raw_path, "x", -1, NULL));

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->escaped_names, ==, 1);

    RhImportPlanEntry *entry = find(plan, "%FF%FE");
    g_assert_nonnull(entry);
    g_assert_cmpuint(entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(entry->roms, 0), ==, "gb/%FF%FE.gb");

    GBytes *raw = g_ptr_array_index(entry->roms_raw, 0);
    gsize len = 0;
    const gchar *data = g_bytes_get_data(raw, &len);
    g_assert_cmpuint(len, ==, sizeof bad_name - 1 + 3);
    g_assert_cmpint(memcmp(data, "gb/", 3), ==, 0);
    g_assert_cmpint(memcmp(data + 3, bad_name, sizeof bad_name - 1), ==, 0);

    gchar *raw_copy = g_strndup(data, len);
    gchar *located = g_build_filename(root, raw_copy, NULL);
    g_assert_true(g_file_test(located, G_FILE_TEST_IS_REGULAR));
    g_free(located);
    g_free(raw_copy);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    g_remove(raw_path);
    g_free(raw_path);
    g_rmdir(gb);
    g_rmdir(root);
    g_free(gb);
    g_free(root);
}
#endif /* !_WIN32 */

/* Windows 宽字符/UTF-8 往返：中文与 emoji 都不能在入口处丢信息。 */
static void test_wide_char_names(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-import-XXXXXX", NULL);

    gchar *gb = g_build_filename(root, "gb", NULL);
    touch(gb, "中文 游戏 🎮.gb");
    touch(gb, "covers/封面 🎨.png");
    g_free(gb);

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->guessed_names, ==, 0);
    g_assert_cmpuint(plan->escaped_names, ==, 0);

    RhImportPlanEntry *entry = find(plan, "gb");
    g_assert_nonnull(entry);
    g_assert_cmpstr(g_ptr_array_index(entry->roms, 0), ==, "中文 游戏 🎮.gb");

    GBytes *raw = g_ptr_array_index(entry->roms_raw, 0);
    gsize len = 0;
    const gchar *data = g_bytes_get_data(raw, &len);
    g_assert_cmpuint(len, ==, strlen("中文 游戏 🎮.gb"));
    g_assert_cmpint(memcmp(data, "中文 游戏 🎮.gb", len), ==, 0);

    g_assert_cmpuint(entry->media->len, ==, 1);
    RhImportMediaFile *media = g_ptr_array_index(entry->media, 0);
    g_assert_cmpstr(media->filename, ==, "covers/封面 🎨.png");

    /* 用原始字节仍能定位（POSIX）或 UTF-8 名仍能定位（Windows） */
    gchar *raw_copy = g_strndup(data, len);
    gchar *rom_path = g_build_filename(root, "gb", raw_copy, NULL);
    g_assert_true(g_file_test(rom_path, G_FILE_TEST_IS_REGULAR));
    g_free(rom_path);
    g_free(raw_copy);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);

    gchar *roms[] = {
        g_build_filename(root, "gb", "中文 游戏 🎮.gb", NULL),
        g_build_filename(root, "gb", "covers", "封面 🎨.png", NULL),
    };
    for (gsize i = 0; i < G_N_ELEMENTS(roms); i++) {
        g_remove(roms[i]);
        g_free(roms[i]);
    }
    gchar *covers = g_build_filename(root, "gb", "covers", NULL);
    g_rmdir(covers);
    g_free(covers);
    gchar *gb_dir = g_build_filename(root, "gb", NULL);
    g_rmdir(gb_dir);
    g_free(gb_dir);
    g_rmdir(root);
    g_free(root);
}

/* ---------------------------------------------------------------------------
 * 执行阶段
 * ------------------------------------------------------------------------- */

static void remove_tree(const gchar *path)
{
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) {
        GDir *dir = g_dir_open(path, 0, NULL);
        if (dir != NULL) {
            const gchar *name;
            while ((name = g_dir_read_name(dir)) != NULL) {
                gchar *child = g_build_filename(path, name, NULL);
                remove_tree(child);
                g_free(child);
            }
            g_dir_close(dir);
        }
        g_rmdir(path);
    } else {
        g_remove(path);
    }
}

static void write_file(const gchar *dir, const gchar *rel, const gchar *content)
{
    gchar *path = g_build_filename(dir, rel, NULL);
    gchar *parent = g_path_get_dirname(path);
    g_mkdir_with_parents(parent, 0755);
    g_assert_true(g_file_set_contents(path, content, -1, NULL));
    g_free(parent);
    g_free(path);
}

static RhStore *open_store_at(const gchar *root)
{
    gchar *db = g_build_filename(root, "romhamster.db", NULL);
    RhErr err = RH_OK;
    RhStore *store = store_open(db, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(store);
    g_free(db);
    return store;
}

static guint32 crc_of(const gchar *path)
{
    RhHashResult hash;
    RhHashOptions options = { .flags = RH_HASH_CRC32 };
    g_assert_cmpint(rh_hash_file(path, &options, &hash), ==, RH_OK);
    g_assert_true(hash.has_crc32);
    return hash.crc32;
}

static gchar *dat_text_for(guint32 crc, gint64 size)
{
    return g_strdup_printf(
        "<?xml version=\"1.0\"?>\n<datafile>\n"
        "<header><name>Test DAT</name><version>1</version></header>\n"
        "<game name=\"gb\"><rom name=\"Tetris (World).gb\" size=\"%"
        G_GINT64_FORMAT "\" crc=\"%08x\"/></game>\n</datafile>\n",
        size, crc);
}

static void test_execute(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    write_file(src, "gb/Tetris (World).gb", "abc");
    write_file(src, "gb/covers/Tetris.png", "img");
    write_file(src, "gb/translation.ips", "patch");

    RhStore *store = open_store_at(lib);

    gchar *rom_path = g_build_filename(src, "gb", "Tetris (World).gb", NULL);
    guint32 crc = crc_of(rom_path);
    g_free(rom_path);

    gchar *dat_text = dat_text_for(crc, 3);
    gchar *dat_path = g_build_filename(lib, "test.dat", NULL);
    g_assert_true(g_file_set_contents(dat_path, dat_text, -1, NULL));
    g_free(dat_text);

    RhDatImportOptions dat_options = { .platform = "gb" };
    RhDatImportStats dat_stats;
    g_assert_cmpint(rh_dat_import(store, dat_path, &dat_options, &dat_stats),
                    ==, RH_OK);
    g_assert_cmpint(dat_stats.entry_count, ==, 1);

    /* DAT 归档进缓存目录后，索引记录的是缓存里的那份。 */
    gchar *dat_cache_dir = rh_path_dat_cache_dir();
    gchar *cached_dat = g_build_filename(dat_cache_dir, "test.dat", NULL);
    gint64 dat_id = 0;
    gchar *stored_sha1 = NULL;
    g_assert_cmpint(store_dat_lookup(store, "gb", cached_dat, &stored_sha1,
                                     &dat_id, NULL), ==, RH_OK);
    g_assert_nonnull(stored_sha1);
    g_free(stored_sha1);
    g_assert_cmpint(dat_id, >, 0);
    g_free(cached_dat);
    g_free(dat_cache_dir);

    gint64 job_id = 0;
    g_assert_cmpint(store_job_create(store, "import", 1, &job_id), ==, RH_OK);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.match_dat = TRUE;
    options.job_id = job_id;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.failed, ==, 0);

    gchar *target = g_build_filename(lib, "gb", "gb", "Tetris (World).gb", NULL);
    g_assert_true(g_file_test(target, G_FILE_TEST_IS_REGULAR));
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(target, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "abc");
    g_free(content);
    gchar *part = g_strdup_printf("%s.romham-part", target);
    g_assert_false(g_file_test(part, G_FILE_TEST_EXISTS));
    g_free(part);
    g_free(target);

    gchar *cover = g_build_filename(lib, "gb", "gb", "covers", "Tetris.png", NULL);
    g_assert_true(g_file_test(cover, G_FILE_TEST_IS_REGULAR));
    g_free(cover);
    gchar *patch = g_build_filename(lib, "gb", "gb", "patcher", "translation.ips", NULL);
    g_assert_true(g_file_test(patch, G_FILE_TEST_IS_REGULAR));
    g_free(patch);
    patch = g_build_filename(lib, "gb", "gb", "translation.ips", NULL);
    g_assert_false(g_file_test(patch, G_FILE_TEST_EXISTS));
    g_free(patch);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(games->len, ==, 1);
    RhGame *game = g_ptr_array_index(games, 0);
    g_assert_cmpstr(game->dir_path, ==, "gb/gb");
    g_assert_cmpstr(game->dat_source, ==, "Test DAT");
    g_assert_cmpuint(strlen(game->id), ==, 8);
    gchar *game_id = g_strdup(game->id);

    GPtrArray *roms = store_roms_for_game(store, game_id, &err);
    g_assert_cmpuint(roms->len, ==, 1);
    RhRomFile *rom = g_ptr_array_index(roms, 0);
    gchar *crc_text = g_strdup_printf("%08x", crc);
    g_assert_cmpstr(rom->crc32, ==, crc_text);
    g_free(crc_text);
    g_assert_cmpstr(rom->filename, ==, "Tetris (World).gb");
    g_assert_true(rom->has_size);
    g_assert_cmpint(rom->size, ==, 3);
    g_assert_cmpint(rom->dat_id, ==, dat_id);
    g_assert_cmpstr(rom->dat_name, ==, "Tetris (World).gb");
    g_ptr_array_unref(roms);

    GPtrArray *media = store_media_for_game(store, game_id, NULL, &err);
    g_assert_cmpuint(media->len, ==, 2);
    gboolean has_cover = FALSE;
    gboolean has_patch = FALSE;
    for (guint i = 0; i < media->len; i++) {
        RhMediaFile *m = g_ptr_array_index(media, i);
        if (g_strcmp0(m->kind, "covers") == 0)
            has_cover = TRUE;
        if (g_strcmp0(m->kind, "patcher") == 0) {
            has_patch = TRUE;
            g_assert_cmpstr(m->filename, ==, "patcher/translation.ips");
        }
    }
    g_assert_true(has_cover);
    g_assert_true(has_patch);
    g_ptr_array_unref(media);

    /* job_items 与游戏记录同事务写入 */
    gchar *db_path = g_build_filename(lib, "romhamster.db", NULL);
    sqlite3 *db = NULL;
    g_assert_cmpint(sqlite3_open(db_path, &db), ==, SQLITE_OK);
    sqlite3_stmt *stmt = NULL;
    g_assert_cmpint(sqlite3_prepare_v2(db,
        "SELECT state, target_id FROM job_items WHERE job_id = ?;", -1, &stmt, NULL),
        ==, SQLITE_OK);
    sqlite3_bind_int64(stmt, 1, job_id);
    g_assert_cmpint(sqlite3_step(stmt), ==, SQLITE_ROW);
    g_assert_cmpstr((const char *)sqlite3_column_text(stmt, 0), ==, "imported");
    g_assert_cmpstr((const char *)sqlite3_column_text(stmt, 1), ==, game_id);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    g_free(db_path);

    g_ptr_array_unref(games);
    g_free(game_id);
    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    g_free(dat_path);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_execute_dat_names(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    write_file(src, "gb/Tetris.gb", "abc");
    RhStore *store = open_store_at(lib);

    gchar *rom_path = g_build_filename(src, "gb", "Tetris.gb", NULL);
    guint32 crc = crc_of(rom_path);
    g_free(rom_path);

    gchar *dat_text = dat_text_for(crc, 3);
    gchar *dat_path = g_build_filename(lib, "test.dat", NULL);
    g_assert_true(g_file_set_contents(dat_path, dat_text, -1, NULL));
    g_free(dat_text);

    RhDatImportOptions dat_options = { .platform = "gb" };
    RhDatImportStats dat_stats;
    g_assert_cmpint(rh_dat_import(store, dat_path, &dat_options, &dat_stats),
                    ==, RH_OK);
    g_assert_cmpint(dat_stats.entry_count, ==, 1);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.match_dat = TRUE;
    options.name_mode = RH_IMPORT_NAMES_DAT;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.renamed, ==, 1);

    /* 来源名 Tetris.gb 被替换为 DAT 标准名 Tetris (World).gb。 */
    gchar *renamed = g_build_filename(lib, "gb", "Tetris", "Tetris (World).gb", NULL);
    g_assert_true(g_file_test(renamed, G_FILE_TEST_IS_REGULAR));
    g_free(renamed);
    gchar *original = g_build_filename(lib, "gb", "Tetris", "Tetris.gb", NULL);
    g_assert_false(g_file_test(original, G_FILE_TEST_EXISTS));
    g_free(original);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 1);
    RhGame *game = g_ptr_array_index(games, 0);
    GPtrArray *roms = store_roms_for_game(store, game->id, &err);
    g_assert_cmpuint(roms->len, ==, 1);
    RhRomFile *rom = g_ptr_array_index(roms, 0);
    g_assert_cmpstr(rom->filename, ==, "Tetris (World).gb");
    g_assert_cmpstr(rom->dat_name, ==, "Tetris (World).gb");
    g_ptr_array_unref(roms);
    g_ptr_array_unref(games);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    g_free(dat_path);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_execute_conflict(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "new");
    write_file(src, "gb/translation.ips", "new-patch");

    /* patcher 下任一目标已存在：整条跳过，原文件与 ROM 都不改。 */
    write_file(lib, "gb/gb/patcher/translation.ips", "old-patch");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.skipped, ==, 1);
    g_assert_cmpuint(stats.imported, ==, 0);

    gchar *target = g_build_filename(lib, "gb", "gb", "patcher", "translation.ips", NULL);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(target, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "old-patch");
    g_free(content);
    gchar *part = g_strdup_printf("%s.romham-part", target);
    g_assert_false(g_file_test(part, G_FILE_TEST_EXISTS));
    g_free(part);
    g_free(target);
    target = g_build_filename(lib, "gb", "gb", "Tetris (World).gb", NULL);
    g_assert_false(g_file_test(target, G_FILE_TEST_EXISTS));
    g_free(target);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 0);
    g_ptr_array_unref(games);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* R9：单独出现的补丁/媒体先判定，再归入已有游戏或空 ROM 新条目。 */
static void test_attachment_flow(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    write_file(src, "hack.ips", "patch-bytes");
    write_file(src, "cover.png", "img-bytes");

    RhStore *store = open_store_at(lib);

    /* 已有游戏：补丁应落到它的 patcher/ 下 */
    RhGame *target = rh_game_new();
    target->id = g_strdup("aaaa0001");
    target->platform = g_strdup("gb");
    target->name = g_strdup("Tetris");
    target->game_main_name = g_strdup("Tetris");
    target->dir_path = g_strdup("gb/Tetris");
    GPtrArray *empty_roms = g_ptr_array_new();
    GPtrArray *empty_media = g_ptr_array_new();
    g_assert_cmpint(store_game_insert(store, target, empty_roms, empty_media, NULL),
                    ==, RH_OK);
    g_ptr_array_free(empty_roms, TRUE);
    g_ptr_array_free(empty_media, TRUE);
    rh_game_free(target);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->pending_attachments, ==, 2);
    g_assert_cmpuint(plan->entries->len, ==, 2);

    RhImportPlanEntry *patch_entry = find(plan, "hack");
    g_assert_nonnull(patch_entry);
    g_assert_true(patch_entry->needs_attach_decision);
    g_assert_true(rh_import_entry_set_attachment(patch_entry, rules,
                                                 RH_ATTACH_PATCH, NULL));
    g_assert_cmpstr(patch_entry->attach_target, ==, "patcher/hack.ips");
    g_assert_cmpuint(patch_entry->roms->len, ==, 1);
    g_assert_null(patch_entry->platform);

    RhImportPlanEntry *media_entry = find(plan, "cover");
    g_assert_nonnull(media_entry);
    g_assert_true(media_entry->needs_attach_decision);
    g_assert_cmpstr(media_entry->attach_media_kind, ==, "covers");
    g_assert_true(rh_import_entry_set_attachment(media_entry, rules,
                                                 RH_ATTACH_MEDIA, "covers"));
    g_assert_cmpstr(media_entry->attach_target, ==, "covers/cover.png");

    g_assert_true(rh_import_entry_assign_attachment_game(patch_entry, store,
                                                         "aaaa0001"));
    g_assert_cmpstr(patch_entry->game_dir, ==, "gb/Tetris");
    g_assert_cmpstr(patch_entry->platform, ==, "gb");

    g_assert_true(rh_import_entry_assign_new_game(media_entry, store,
                                                  "My Cover Game", "gb", lib));
    g_assert_cmpstr(media_entry->game_dir, ==, "gb/My Cover Game");
    rh_import_plan_set_root(plan, lib);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 2);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.failed, ==, 0);

    gchar *patch_path =
        g_build_filename(lib, "gb", "Tetris", "patcher", "hack.ips", NULL);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(patch_path, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "patch-bytes");
    g_free(content);
    g_free(patch_path);

    /* 媒体与主 ROM 同名；空 ROM 条目退回游戏名做主名。 */
    gchar *cover_path = g_build_filename(lib, "gb", "My Cover Game", "covers",
                                         "My Cover Game.png", NULL);
    g_assert_true(g_file_test(cover_path, G_FILE_TEST_IS_REGULAR));
    g_free(cover_path);

    /* 空 ROM 新条目：games 有行、roms 为空、covers 一条 */
    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 2);
    const RhGame *created = NULL;
    for (guint i = 0; i < games->len; i++) {
        const RhGame *game = g_ptr_array_index(games, i);
        if (g_strcmp0(game->dir_path, "gb/My Cover Game") == 0)
            created = game;
    }
    g_assert_nonnull(created);
    g_assert_cmpstr(created->platform, ==, "gb");
    GPtrArray *roms = store_roms_for_game(store, created->id, &err);
    g_assert_cmpuint(roms->len, ==, 0);
    g_ptr_array_unref(roms);
    GPtrArray *media = store_media_for_game(store, created->id, NULL, &err);
    g_assert_cmpuint(media->len, ==, 1);
    RhMediaFile *cover = g_ptr_array_index(media, 0);
    g_assert_cmpstr(cover->kind, ==, "covers");
    g_assert_cmpstr(cover->filename, ==, "covers/My Cover Game.png");
    g_ptr_array_unref(media);
    g_ptr_array_unref(games);

    /* 再次导入同一来源：附件内容重复，执行时整条跳过。 */
    RhImportPlan *again = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    RhImportPlanEntry *patch_again = find(again, "hack");
    g_assert_nonnull(patch_again);
    g_assert_true(rh_import_entry_set_attachment(patch_again, rules,
                                                 RH_ATTACH_PATCH, NULL));
    g_assert_true(rh_import_entry_assign_attachment_game(patch_again, store,
                                                         "aaaa0001"));
    RhImportPlanEntry *media_again = find(again, "cover");
    g_assert_nonnull(media_again);
    g_assert_true(rh_import_entry_set_attachment(media_again, rules,
                                                 RH_ATTACH_MEDIA, "covers"));
    g_assert_true(rh_import_entry_assign_new_game(media_again, store,
                                                  "My Cover Game", "gb", lib));
    rh_import_plan_set_root(again, lib);
    g_assert_cmpint(rh_import_plan_detect_duplicates(again, store, lib, rules,
                                                     &err),
                    ==, RH_OK);
    g_assert_true(patch_again->attach_duplicate);
    g_assert_true(media_again->attach_duplicate);

    RhImportExecStats stats2;
    g_assert_cmpint(rh_import_execute(store, rules, again, &options, &stats2),
                    ==, RH_OK);
    g_assert_cmpuint(stats2.imported, ==, 0);
    g_assert_cmpuint(stats2.skipped, ==, 2);
    rh_import_plan_free(again);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 媒体落盘名跟主 ROM 走（不是游戏名、不是源文件名）；同名冲突用 -1。 */
static void test_attachment_media_rom_name(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "boxartA.png", "cover-a");
    write_file(src, "boxartB.png", "cover-b");

    RhStore *store = open_store_at(lib);

    RhGame *target = rh_game_new();
    target->id = g_strdup("bbbb0002");
    target->platform = g_strdup("gb");
    target->name = g_strdup("Tetris");
    target->game_main_name = g_strdup("Tetris");
    target->dir_path = g_strdup("gb/Tetris");
    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    RhRomFile *rom = rh_rom_file_new();
    rom->filename = g_strdup("Tetris (World).gb");
    g_ptr_array_add(roms, rom);
    GPtrArray *media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    g_assert_cmpint(store_game_insert(store, target, roms, media, NULL),
                    ==, RH_OK);
    g_ptr_array_unref(roms);
    g_ptr_array_unref(media);
    rh_game_free(target);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->pending_attachments, ==, 2);

    RhImportPlanEntry *first = find(plan, "boxartA");
    RhImportPlanEntry *second = find(plan, "boxartB");
    g_assert_nonnull(first);
    g_assert_nonnull(second);
    g_assert_true(rh_import_entry_set_attachment(first, rules, RH_ATTACH_MEDIA,
                                                 "covers"));
    g_assert_true(rh_import_entry_set_attachment(second, rules, RH_ATTACH_MEDIA,
                                                 "covers"));
    g_assert_true(rh_import_entry_assign_attachment_game(first, store,
                                                         "bbbb0002"));
    g_assert_true(rh_import_entry_assign_attachment_game(second, store,
                                                         "bbbb0002"));
    g_assert_cmpstr(first->attach_target, ==, "covers/Tetris (World).png");
    g_assert_cmpstr(second->attach_target, ==, "covers/Tetris (World).png");
    rh_import_plan_set_root(plan, lib);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 2);

    gchar *named = g_build_filename(lib, "gb", "Tetris", "covers",
                                    "Tetris (World).png", NULL);
    gchar *renamed = g_build_filename(lib, "gb", "Tetris", "covers",
                                      "Tetris (World)-1.png", NULL);
    g_assert_true(g_file_test(named, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(renamed, G_FILE_TEST_IS_REGULAR));
    g_free(named);
    g_free(renamed);

    GPtrArray *stored = store_media_for_game(store, "bbbb0002", NULL, &err);
    g_assert_cmpuint(stored->len, ==, 2);
    g_ptr_array_unref(stored);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_collision_coexist(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "new");
    write_file(lib, "gb/Tetris (World)/Tetris (World).gb", "old");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    rh_import_plan_detect_collisions(plan, lib);
    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpuint(entry->collisions->len, ==, 1);
    entry->collision_action = RH_COLLISION_COEXIST;

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);

    gchar *old_path =
        g_build_filename(lib, "gb", "Tetris (World)", "Tetris (World).gb", NULL);
    gchar *old = NULL;
    g_assert_true(g_file_get_contents(old_path, &old, NULL, NULL));
    g_assert_cmpstr(old, ==, "old");
    g_free(old);
    g_free(old_path);

    gchar *new_path = g_build_filename(lib, "gb", "Tetris (World)",
                                       "Tetris (World) (2).gb", NULL);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(new_path, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "new");
    g_free(content);
    g_free(new_path);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 1);
    const RhGame *game = g_ptr_array_index(games, 0);
    GPtrArray *roms = store_roms_for_game(store, game->id, &err);
    g_assert_cmpuint(roms->len, ==, 1);
    g_assert_cmpstr(((RhRomFile *)g_ptr_array_index(roms, 0))->filename,
                    ==, "Tetris (World) (2).gb");
    g_ptr_array_unref(roms);
    g_ptr_array_unref(games);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_collision_overwrite(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "new");
    write_file(lib, "gb/Tetris (World)/Tetris (World).gb", "old");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    rh_import_plan_detect_collisions(plan, lib);
    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpuint(entry->collisions->len, ==, 1);
    entry->collision_action = RH_COLLISION_OVERWRITE;

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);

    gchar *target = g_build_filename(lib, "gb", "Tetris (World)",
                                     "Tetris (World).gb", NULL);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(target, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "new");
    g_free(content);
    g_free(target);

    /* 旧文件必须进回收库，而不是直接丢失。 */
    GPtrArray *items = rh_trash_list(store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(items->len, ==, 1);
    g_ptr_array_unref(items);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 目录名指明了平台，但里面混入其它平台的 ROM：不能静默归到目录平台，
 * 整条改为“待指定”，由用户决定。 */
static void test_platform_dir_mismatch(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-mixed-XXXXXX", NULL);
    touch(root, "gb/Tetris (World).gb");
    touch(root, "gb/Stray.nes");

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    /* 平台名目录当容器：每个文件各成一条，混入的 .nes 转待指定 */
    g_assert_cmpuint(plan->entries->len, ==, 2);

    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, i);
        const gchar *rom = g_ptr_array_index(entry->roms, 0);
        if (g_str_has_suffix(rom, ".gb")) {
            g_assert_cmpstr(entry->platform, ==, "gb");
            g_assert_false(entry->ambiguous);
        } else {
            g_assert_null(entry->platform);
            g_assert_true(entry->ambiguous);
        }
    }

    rh_import_plan_free(plan);

    /* 只剩一个游戏文件时不再当容器，整目录按目录名判定。 */
    gchar *stray = g_build_filename(root, "gb", "Stray.nes", NULL);
    g_remove(stray);
    g_free(stray);
    plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);
    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpstr(entry->platform, ==, "gb");
    g_assert_false(entry->ambiguous);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);

    gchar *rom = g_build_filename(root, "gb", "Tetris (World).gb", NULL);
    gchar *gbdir = g_build_filename(root, "gb", NULL);
    g_remove(rom);
    g_rmdir(gbdir);
    g_rmdir(root);
    g_free(rom);
    g_free(gbdir);
    g_free(root);
}

/* 直接拖入的目录本身叫 psp 之类时，顶层文件按目录名定平台；
 * 容器扩展名同时写进 rom_format；混入其它平台文件则整条转待指定。 */
static void test_plan_source_dir_hint(void)
{
    RhPlatformRules *rules = load();
    gchar *tmp = g_dir_make_tmp("romham-hint-XXXXXX", NULL);
    gchar *psp = g_build_filename(tmp, "psp", NULL);
    touch(psp, "Game One.chd");

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, psp, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpstr(entry->platform, ==, "psp");
    g_assert_cmpstr(entry->rom_format, ==, "chd");
    rh_import_plan_free(plan);

    touch(psp, "Stray.nes");
    plan = rh_import_plan_scan(rules, psp, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 2);
    /* 顶层文件各自成条目：.chd 仍按 psp，混入的 .nes 转待指定 */
    for (guint i = 0; i < plan->entries->len; i++) {
        entry = g_ptr_array_index(plan->entries, i);
        const gchar *rom = g_ptr_array_index(entry->roms, 0);
        if (g_str_has_suffix(rom, ".chd")) {
            g_assert_cmpstr(entry->platform, ==, "psp");
        } else {
            g_assert_null(entry->platform);
            g_assert_true(entry->ambiguous);
        }
    }
    rh_import_plan_free(plan);

    rh_platform_rules_free(rules);

    gchar *chd = g_build_filename(psp, "Game One.chd", NULL);
    gchar *nes = g_build_filename(psp, "Stray.nes", NULL);
    g_remove(chd);
    g_remove(nes);
    g_rmdir(psp);
    g_rmdir(tmp);
    g_free(chd);
    g_free(nes);
    g_free(psp);
    g_free(tmp);
}

/* 同一目录里仅碟号不同的文件要合成一条多碟游戏，才能生成 m3u。 */
static void test_plan_multidisc_merge(void)
{
    RhPlatformRules *rules = load();
    gchar *root = g_dir_make_tmp("romham-disc-XXXXXX", NULL);
    touch(root, "jie (Disc 1).chd");
    touch(root, "jie (Disc 2).chd");

    RhErr err = RH_ERR_INVALID;
    RhImportPlan *plan = rh_import_plan_scan(rules, root, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpstr(entry->name, ==, "jie");
    g_assert_cmpuint(entry->roms->len, ==, 2);
    g_assert_cmpstr(entry->rom_format, ==, "chd");

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);

    gchar *d1 = g_build_filename(root, "jie (Disc 1).chd", NULL);
    gchar *d2 = g_build_filename(root, "jie (Disc 2).chd", NULL);
    g_remove(d1);
    g_remove(d2);
    g_rmdir(root);
    g_free(d1);
    g_free(d2);
    g_free(root);
}

/* 同一目录导入两次：第二次会同时命中“重复”与“目标同名”。
 * 查重处置必须先生效，且已处置的 ROM 不再作为冲突重复询问；
 * 覆盖/共存都必须计入成功，而不是“成功0 跳过1”。 */
static void import_once(RhStore *store, RhPlatformRules *rules,
                        const gchar *src, const gchar *lib)
{
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    rh_import_plan_free(plan);
}

static RhImportExecStats import_again(RhStore *store, RhPlatformRules *rules,
                                      const gchar *src, const gchar *lib,
                                      RhDupAction dup_action,
                                      gint64 *out_job_id)
{
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpint(rh_import_plan_detect_duplicates(plan, store, lib, rules,
                                                     &err), ==, RH_OK);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(entry->dups->len, ==, 1);
    g_assert_true(rh_import_dup_set_action(entry, 0, dup_action));

    rh_import_plan_detect_collisions(plan, lib);
    /* 已由查重处置的 ROM 不再出现在冲突清单里。 */
    g_assert_cmpuint(entry->collisions->len, ==, 0);
    entry->collision_action = RH_COLLISION_SKIP;

    gint64 job_id = 0;
    if (out_job_id != NULL)
        g_assert_cmpint(store_job_create(store, "import", 1, &job_id),
                        ==, RH_OK);
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.job_id = job_id;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    if (out_job_id != NULL)
        *out_job_id = job_id;
    rh_import_plan_free(plan);
    return stats;
}

static void test_dup_reimport_overwrite(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "old");

    RhStore *store = open_store_at(lib);
    import_once(store, rules, src, lib);

    /* 把库内文件改脏：覆盖成功后应恢复成来源内容。 */
    write_file(lib, "gb/gb/Tetris (World).gb", "edited");

    gint64 job_id = 0;
    RhImportExecStats stats = import_again(store, rules, src, lib,
                                           RH_DUP_OVERWRITE, &job_id);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.dup_overwritten, ==, 1);

    /* 覆盖写入同样记录源 → 入库映射，结果详情才能看到覆盖了哪些文件。 */
    RhErr err = RH_OK;
    GPtrArray *job_items = store_job_items_list(store, job_id, &err);
    g_assert_cmpuint(job_items->len, ==, 1);
    const RhJobItem *job_item = g_ptr_array_index(job_items, 0);
    g_assert_cmpstr(job_item->message, ==,
                    RH_WRITES_MAGIC "\n"
                    "Tetris (World).gb\tTetris (World).gb\n");
    g_ptr_array_unref(job_items);

    gchar *target = g_build_filename(lib, "gb", "Tetris (World)",
                                     "Tetris (World).gb", NULL);
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(target, &content, NULL, NULL));
    g_assert_cmpstr(content, ==, "old");
    g_free(content);
    g_free(target);

    /* 被替换的旧文件进回收库，而不是直接丢失。 */
    GPtrArray *items = rh_trash_list(store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(items->len, ==, 1);
    g_ptr_array_unref(items);

    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_dup_reimport_coexist(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "same");

    RhStore *store = open_store_at(lib);
    import_once(store, rules, src, lib);

    RhImportExecStats stats = import_again(store, rules, src, lib,
                                           RH_DUP_MERGE, NULL);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.dup_coexisted, ==, 1);

    gchar *coexist = g_build_filename(lib, "gb", "Tetris (World)",
                                      "Tetris (World) (2).gb", NULL);
    g_assert_true(g_file_test(coexist, G_FILE_TEST_EXISTS));
    g_free(coexist);

    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 多碟游戏重复导入并选共存：m3u 已存在不能被当成冲突整条跳过。 */
static void test_reimport_multidisc_coexist(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "psp/jie (Disc 1).cso", "disc-one");
    write_file(src, "psp/jie (Disc 2).cso", "disc-two");

    RhStore *store = open_store_at(lib);
    RhErr first_err = RH_OK;
    RhImportPlan *first_plan = rh_import_plan_scan(rules, src, &first_err);
    g_assert_cmpint(first_err, ==, RH_OK);
    g_assert_cmpuint(first_plan->entries->len, ==, 1);
    RhImportExecOptions first_options = {0};
    first_options.root = lib;
    first_options.source_dir = src;
    first_options.generate_m3u = TRUE;
    RhImportExecStats first_stats;
    g_assert_cmpint(rh_import_execute(store, rules, first_plan, &first_options,
                                      &first_stats), ==, RH_OK);
    g_assert_cmpuint(first_stats.imported, ==, 1);
    rh_import_plan_free(first_plan);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpuint(entry->roms->len, ==, 2);
    g_assert_cmpint(rh_import_plan_detect_duplicates(plan, store, lib, rules, &err),
                    ==, RH_OK);
    g_assert_cmpuint(entry->dups->len, ==, 2);
    RhImportDupSet set;
    g_assert_true(rh_import_entry_dup_set(entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_ALL_SAME_GAME);
    g_assert_true(set.has_library_target);
    g_assert_cmpuint(set.dup_count, ==, 2);
    g_assert_cmpuint(set.rom_total, ==, 2);
    rh_import_dup_set_clear(&set);
    g_assert_true(rh_import_entry_set_dup_action(entry, RH_DUP_MERGE));

    rh_import_plan_detect_collisions(plan, lib);
    entry->collision_action = RH_COLLISION_SKIP;

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.generate_m3u = TRUE;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.dup_coexisted, ==, 2);

    /* 归入已有游戏：重写原 m3u，包含原有碟和新加入的碟，不生成 "(2).m3u"。 */
    gchar *m3u = g_build_filename(lib, "psp", "jie", "jie.m3u", NULL);
    gchar *m3u2 = g_build_filename(lib, "psp", "jie", "jie (2).m3u", NULL);
    g_assert_true(g_file_test(m3u, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(m3u2, G_FILE_TEST_EXISTS));
    gchar *content = NULL;
    gsize content_len = 0;
    g_assert_true(g_file_get_contents(m3u, &content, &content_len, NULL));
    g_assert_nonnull(strstr(content, "jie (Disc 1).cso\n"));
    g_assert_nonnull(strstr(content, "jie (Disc 2).cso\n"));
    g_assert_nonnull(strstr(content, "jie (Disc 1) (2).cso\n"));
    g_assert_nonnull(strstr(content, "jie (Disc 2) (2).cso\n"));
    g_free(content);
    g_free(m3u2);
    g_free(m3u);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_execute_rollback(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "abc");

    RhStore *store = open_store_at(lib);

    /* 用普通文件占住 gb 目录名，让复制阶段必然失败；用于验证插入回滚。 */
    write_file(lib, "gb", "blocker");

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    GLogLevelFlags fatal = g_log_set_always_fatal(0);
    RhErr exec_err = rh_import_execute(store, rules, plan, &options, &stats);
    g_log_set_always_fatal(fatal);
    g_assert_cmpint(exec_err, ==, RH_OK);
    g_assert_cmpuint(stats.failed, ==, 1);
    g_assert_cmpuint(stats.imported, ==, 0);

    /* 游戏行已回滚；占位文件保持原样。 */
    gchar *target = g_build_filename(lib, "gb", "Tetris",
                                     "Tetris.gb", NULL);
    g_assert_false(g_file_test(target, G_FILE_TEST_EXISTS));
    g_free(target);
    gchar *gb_path = g_build_filename(lib, "gb", NULL);
    g_assert_true(g_file_test(gb_path, G_FILE_TEST_IS_REGULAR));
    gchar *blocked = NULL;
    g_assert_true(g_file_get_contents(gb_path, &blocked, NULL, NULL));
    g_assert_cmpstr(blocked, ==, "blocker");
    g_free(blocked);
    g_free(gb_path);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 0);
    g_ptr_array_unref(games);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

typedef struct {
    int calls;
} CancelState;

static gboolean cancel_after_first(gpointer data)
{
    CancelState *state = data;
    state->calls++;
    return state->calls > 1;
}

static void test_execute_cancel(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "abc");
    write_file(src, "snes/Super Metroid.sfc", "xyz");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 2);

    CancelState cancel = {0};
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.cancel = cancel_after_first;
    options.cancel_data = &cancel;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_ERR_CANCELLED);
    g_assert_true(stats.cancelled);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.failed, ==, 0);

    /* 第一个条目已提交，第二个没动 */
    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 1);
    g_ptr_array_unref(games);

    gchar *gb_target = g_build_filename(lib, "gb", "Tetris (World)",
                                        "Tetris (World).gb", NULL);
    gchar *snes_target = g_build_filename(lib, "snes", "snes", "Super Metroid.sfc", NULL);
    int present = (g_file_test(gb_target, G_FILE_TEST_EXISTS) ? 1 : 0)
                + (g_file_test(snes_target, G_FILE_TEST_EXISTS) ? 1 : 0);
    g_assert_cmpint(present, ==, 1);
    g_free(gb_target);
    g_free(snes_target);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_execute_multidisc(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Multi (Disc 1).gb", "one");
    write_file(src, "gb/Multi (Disc 2).gb", "two");
    write_file(src, "gb/fix.ips", "g");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);
    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpuint(entry->roms->len, ==, 2);
    g_assert_cmpuint(entry->patches->len, ==, 1);

    gint64 job_id = 0;
    g_assert_cmpint(store_job_create(store, "import", 1, &job_id), ==, RH_OK);
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.generate_m3u = TRUE;
    options.job_id = job_id;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);

    /* 多碟结果按源 → 入库名逐条记录，m3u 只有入库名（源为空）。 */
    GPtrArray *job_items = store_job_items_list(store, job_id, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(job_items->len, ==, 1);
    const RhJobItem *job_item = g_ptr_array_index(job_items, 0);
    g_assert_cmpstr(job_item->message, ==,
                    RH_WRITES_MAGIC "\n"
                    "Multi (Disc 1).gb\tMulti (Disc 1).gb\n"
                    "Multi (Disc 2).gb\tMulti (Disc 2).gb\n"
                    "fix.ips\tpatcher/fix.ips\n"
                    "\tgb.m3u\n");
    g_ptr_array_unref(job_items);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 1);
    RhGame *game = g_ptr_array_index(games, 0);
    g_assert_true(game->is_multi_disc);
    g_assert_cmpstr(game->patch_type, ==, "generic");
    gchar *game_id = g_strdup(game->id);

    GPtrArray *roms = store_roms_for_game(store, game_id, &err);
    g_assert_cmpuint(roms->len, ==, 2);
    gint disc_sum = 0;
    for (guint i = 0; i < roms->len; i++) {
        RhRomFile *rom = g_ptr_array_index(roms, i);
        g_assert_cmpint(rom->disc_no, >, 0);
        disc_sum += rom->disc_no;
    }
    g_assert_cmpint(disc_sum, ==, 3);
    g_ptr_array_unref(roms);

    gchar *m3u = g_build_filename(lib, "gb", "gb", "gb.m3u", NULL);
    g_assert_true(g_file_test(m3u, G_FILE_TEST_IS_REGULAR));
    gchar *content = NULL;
    g_assert_true(g_file_get_contents(m3u, &content, NULL, NULL));
    g_assert_cmpstr(content, ==,
                    "Multi (Disc 1).gb\nMulti (Disc 2).gb\n");
    g_free(content);
    gchar *part = g_strdup_printf("%s.romham-part", m3u);
    g_assert_false(g_file_test(part, G_FILE_TEST_EXISTS));
    g_free(part);
    g_free(m3u);

    g_ptr_array_unref(games);
    g_free(game_id);
    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* ---------------------------------------------------------------------------
 * 压缩包分流
 * ------------------------------------------------------------------------- */

static void build_zip(const gchar *path, const gchar *const *names)
{
    struct archive *writer = archive_write_new();
    g_assert_nonnull(writer);
    g_assert_cmpint(archive_write_set_format_zip(writer), ==, ARCHIVE_OK);
    g_assert_cmpint(archive_write_open_filename(writer, path), ==, ARCHIVE_OK);
    for (guint i = 0; names[i] != NULL; i++) {
        struct archive_entry *entry = archive_entry_new();
        archive_entry_set_pathname(entry, names[i]);
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_perm(entry, 0644);
        archive_entry_set_size(entry, 3);
        g_assert_cmpint(archive_write_header(writer, entry), ==, ARCHIVE_OK);
        g_assert_cmpint(archive_write_data(writer, "abc", 3), ==, 3);
        archive_entry_free(entry);
    }
    g_assert_cmpint(archive_write_close(writer), ==, ARCHIVE_OK);
    g_assert_cmpint(archive_write_free(writer), ==, ARCHIVE_OK);
}

static RhImportPlanEntry *find_entry(RhImportPlan *plan, const gchar *name)
{
    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, i);
        if (g_strcmp0(entry->name, name) == 0)
            return entry;
    }
    return NULL;
}

static void test_scan_archive_branches(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    const gchar *single[] = { "Tetris (World).gb", NULL };
    gchar *path = g_build_filename(src, "single.zip", NULL);
    build_zip(path, single);
    g_free(path);

    const gchar *arcade[] = { "sf2.rom", "sf2.bin", "sf2.z80", NULL };
    path = g_build_filename(src, "sf2.zip", NULL);
    build_zip(path, arcade);
    g_free(path);

    const gchar *mixed[] = { "Tetris (World).gb", "cover.png", NULL };
    path = g_build_filename(src, "mixed.zip", NULL);
    build_zip(path, mixed);
    g_free(path);

    const gchar *patches[] = { "fix.ips", "fix.bps", NULL };
    path = g_build_filename(src, "fixes.zip", NULL);
    build_zip(path, patches);
    g_free(path);

    const gchar *ambiguous[] = { "game.bin", NULL };
    path = g_build_filename(src, "ambiguous.zip", NULL);
    build_zip(path, ambiguous);
    g_free(path);

    /* 实机验收的混装目录：三个单 ROM 压缩包（1 个 md、2 个 sfc）都必须
     * 由包内内容定出平台，不能再按外层 .zip 后缀弹「指定平台」框。 */
    const gchar *md_rom[] = { "Sonic.md", NULL };
    path = g_build_filename(src, "sonic.zip", NULL);
    build_zip(path, md_rom);
    g_free(path);

    const gchar *sfc_rom[] = { "Mario.sfc", NULL };
    path = g_build_filename(src, "mario.zip", NULL);
    build_zip(path, sfc_rom);
    g_free(path);

    const gchar *sfc_rom_with_nfo[] = { "Zelda.sfc", "release.nfo", NULL };
    path = g_build_filename(src, "zelda.zip", NULL);
    build_zip(path, sfc_rom_with_nfo);
    g_free(path);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 8);
    g_assert_cmpuint(plan->skipped_mixed_archives, ==, 1);
    g_assert_cmpuint(plan->skipped_patch_archives, ==, 1);
    g_assert_cmpuint(plan->skipped_ambiguous_archives, ==, 1);

    RhImportPlanEntry *single_entry = find_entry(plan, "single");
    g_assert_nonnull(single_entry);
    g_assert_cmpstr(single_entry->platform, ==, "gb");
    g_assert_false(single_entry->is_arcade);
    g_assert_cmpstr(single_entry->rom_format, ==, "zip");

    RhImportPlanEntry *arcade_entry = find_entry(plan, "sf2");
    g_assert_nonnull(arcade_entry);
    g_assert_true(arcade_entry->is_arcade);
    g_assert_cmpstr(arcade_entry->rom_format, ==, "zip");
    /* 顶层 `.zip` 同时命中多个街机平台，不猜平台，执行阶段会跳过 */
    g_assert_null(arcade_entry->platform);
    /* 街机包内的 .bin/.rom 命中一堆家用机平台，不能拿来当候选 */
    g_assert_null(arcade_entry->platform_candidates);

    RhImportPlanEntry *ambiguous_entry = find_entry(plan, "ambiguous");
    g_assert_nonnull(ambiguous_entry);
    g_assert_null(ambiguous_entry->platform);
    g_assert_true(ambiguous_entry->ambiguous);
    g_assert_false(ambiguous_entry->is_arcade);
    g_assert_cmpstr(ambiguous_entry->rom_format, ==, "zip");
    /* 「指定平台」框的候选来自包内内容，而不是外层 .zip 后缀 */
    g_assert_nonnull(ambiguous_entry->platform_candidates);
    g_assert_cmpuint(ambiguous_entry->platform_candidates->len, >, 1);

    /* 混装包同样整包入库，平台留待预扫描交互指定 */
    RhImportPlanEntry *mixed_entry = find_entry(plan, "mixed");
    g_assert_nonnull(mixed_entry);
    g_assert_null(mixed_entry->platform);
    g_assert_true(mixed_entry->ambiguous);
    g_assert_false(mixed_entry->is_arcade);
    g_assert_cmpstr(mixed_entry->rom_format, ==, "zip");

    RhImportPlanEntry *patch_entry = find_entry(plan, "fixes.zip");
    g_assert_nonnull(patch_entry);
    g_assert_true(patch_entry->is_patch_bundle);
    g_assert_null(patch_entry->target_game_id);
    g_assert_null(patch_entry->platform);
    g_assert_cmpuint(patch_entry->roms->len, ==, 1);
    g_assert_cmpstr(g_ptr_array_index(patch_entry->roms, 0), ==, "fixes.zip");
    g_assert_cmpuint(patch_entry->patches->len, ==, 2);

    RhImportPlanEntry *md_entry = find_entry(plan, "sonic");
    g_assert_nonnull(md_entry);
    g_assert_cmpstr(md_entry->platform, ==, "megadrive");
    g_assert_false(md_entry->ambiguous);

    RhImportPlanEntry *sfc_entry = find_entry(plan, "mario");
    g_assert_nonnull(sfc_entry);
    g_assert_cmpstr(sfc_entry->platform, ==, "snes");
    g_assert_false(sfc_entry->ambiguous);

    /* 包内多一个 .nfo 杂项不影响「单 ROM 包」判定 */
    RhImportPlanEntry *sfc_nfo_entry = find_entry(plan, "zelda");
    g_assert_nonnull(sfc_nfo_entry);
    g_assert_cmpstr(sfc_nfo_entry->platform, ==, "snes");
    g_assert_false(sfc_nfo_entry->ambiguous);
    g_assert_cmpuint(plan->skipped_mixed_archives, ==, 1);

    /* 普通归档按整包入库；未归属纯补丁包与其余待定条目跳过。 */
    RhStore *store = open_store_at(lib);
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 4);
    g_assert_cmpuint(stats.skipped, ==, 4);

    gchar *copied_single = g_build_filename(lib, "gb", "single", "single.zip", NULL);
    g_assert_true(g_file_test(copied_single, G_FILE_TEST_IS_REGULAR));
    g_free(copied_single);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 4);
    RhGame *only = g_ptr_array_index(games, 0);
    g_assert_cmpstr(only->rom_format, ==, "zip");
    g_assert_false(only->is_arcade);
    g_ptr_array_unref(games);

    store_close(store);
    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_patch_bundle(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    const gchar *members[] = {
        "fix.ips", "mods/fix.bps", "readme.txt", NULL
    };
    gchar *archive = g_build_filename(src, "fixes.zip", NULL);
    build_zip(archive, members);
    g_free(archive);

    RhStore *store = open_store_at(lib);
    RhGame *target = rh_game_new();
    target->id = g_strdup("game0001");
    target->platform = g_strdup("gb");
    target->name = g_strdup("Tetris");
    target->game_main_name = g_strdup("Tetris");
    target->dir_path = g_strdup("gb/Tetris");
    g_free(target->patch_type);
    target->patch_type = g_strdup("platform");
    g_assert_cmpint(store_game_insert(store, target, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(target);

    RhGame *conflict = rh_game_new();
    conflict->id = g_strdup("game0002");
    conflict->platform = g_strdup("gb");
    conflict->name = g_strdup("Conflict");
    conflict->game_main_name = g_strdup("Conflict");
    conflict->dir_path = g_strdup("gb/Conflict");
    g_assert_cmpint(store_game_insert(store, conflict, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(conflict);
    write_file(lib, "gb/Conflict/patcher/mods/fix.bps", "old");

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);
    RhImportPlanEntry *entry = find_entry(plan, "fixes.zip");
    g_assert_nonnull(entry);
    g_assert_true(entry->is_patch_bundle);
    g_assert_cmpuint(entry->patches->len, ==, 2);
    g_assert_cmpstr(g_ptr_array_index(entry->patches, 0), ==, "fix.ips");
    g_assert_cmpstr(g_ptr_array_index(entry->patches, 1), ==, "mods/fix.bps");

    g_assert_false(rh_import_entry_assign_patch_target(NULL, store, "game0001"));
    g_assert_false(rh_import_entry_assign_patch_target(entry, store, "missing"));
    g_assert_null(entry->target_game_id);

    /* 嵌套补丁目标冲突时，前面的补丁也不能落盘或入库。 */
    g_assert_true(rh_import_entry_assign_patch_target(entry, store, "game0002"));
    g_assert_cmpstr(entry->platform, ==, "gb");
    g_assert_cmpstr(entry->game_dir, ==, "gb/Conflict");
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 0);
    g_assert_cmpuint(stats.skipped, ==, 1);
    g_assert_cmpuint(stats.failed, ==, 0);
    gchar *path = g_build_filename(lib, "gb", "Conflict", "patcher", "fix.ips", NULL);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);
    GPtrArray *media = store_media_for_game(store, "game0002", "patcher", &err);
    g_assert_cmpuint(media->len, ==, 0);
    g_ptr_array_unref(media);

    g_assert_true(rh_import_entry_assign_patch_target(entry, store, "game0001"));
    g_assert_cmpstr(entry->target_game_id, ==, "game0001");
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.skipped, ==, 0);
    g_assert_cmpuint(stats.failed, ==, 0);

    path = g_build_filename(lib, "gb", "Tetris", "patcher", "fix.ips", NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_IS_REGULAR));
    g_free(path);
    path = g_build_filename(lib, "gb", "Tetris", "patcher", "mods", "fix.bps", NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_IS_REGULAR));
    g_free(path);
    path = g_build_filename(lib, "gb", "Tetris", "patcher", "readme.txt", NULL);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);
    path = g_build_filename(lib, "gb", "Tetris", "fix.ips", NULL);
    g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);

    media = store_media_for_game(store, "game0001", "patcher", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 2);
    gboolean has_root_patch = FALSE;
    gboolean has_nested_patch = FALSE;
    for (guint i = 0; i < media->len; i++) {
        RhMediaFile *patch = g_ptr_array_index(media, i);
        g_assert_true(patch->has_size);
        g_assert_cmpint(patch->size, ==, 3);
        if (g_strcmp0(patch->filename, "patcher/fix.ips") == 0)
            has_root_patch = TRUE;
        if (g_strcmp0(patch->filename, "patcher/mods/fix.bps") == 0)
            has_nested_patch = TRUE;
    }
    g_assert_true(has_root_patch);
    g_assert_true(has_nested_patch);
    g_ptr_array_unref(media);

    target = store_game_get(store, "game0001", &err);
    g_assert_nonnull(target);
    g_assert_cmpstr(target->patch_type, ==, "mixed");
    rh_game_free(target);
    RhGameFilter filter = {0};
    g_assert_cmpint(store_games_count(store, &filter, &err), ==, 2);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

static void test_assign_platform(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "game.bin", "abc");

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 1);

    RhImportPlanEntry *entry = find_entry(plan, "game");
    g_assert_nonnull(entry);
    g_assert_null(entry->platform);
    g_assert_null(entry->game_dir);
    g_assert_true(entry->ambiguous);

    g_assert_false(rh_import_entry_assign_platform(NULL, "megadrive", lib));
    g_assert_false(rh_import_entry_assign_platform(entry, NULL, lib));
    g_assert_false(rh_import_entry_assign_platform(entry, "", lib));
    g_assert_false(rh_import_entry_assign_platform(entry, "megadrive", NULL));
    g_assert_null(entry->platform);

    gchar *target = g_build_filename(lib, "megadrive", "game", NULL);
    g_assert_cmpint(g_mkdir_with_parents(target, 0755), ==, 0);
    g_assert_true(rh_import_entry_assign_platform(entry, "megadrive", lib));
    g_assert_cmpstr(entry->platform, ==, "megadrive");
    g_assert_cmpstr(entry->game_dir, ==, "megadrive/game");
    g_assert_false(entry->ambiguous);
    g_assert_true(entry->target_exists);
    g_free(target);

    g_assert_true(rh_import_entry_assign_platform(entry, "snes", lib));
    g_assert_cmpstr(entry->platform, ==, "snes");
    g_assert_cmpstr(entry->game_dir, ==, "snes/game");
    g_assert_false(entry->target_exists);

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* ---------------------------------------------------------------------------
 * 作业续做
 * ------------------------------------------------------------------------- */

static void test_execute_resume(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Tetris (World).gb", "abc");
    write_file(src, "snes/Super Metroid.sfc", "xyz");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 2);

    gint64 job_id = 0;
    g_assert_cmpint(store_job_create(store, "import", 2, &job_id), ==, RH_OK);

    /* 第一次：导入第一条后取消，作业落为 cancelled */
    CancelState cancel = {0};
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.job_id = job_id;
    options.cancel = cancel_after_first;
    options.cancel_data = &cancel;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_ERR_CANCELLED);
    g_assert_cmpuint(stats.imported, ==, 1);

    GPtrArray *unfinished = store_job_list_unfinished(store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(unfinished->len, ==, 1);
    g_assert_cmpint(((RhJobInfo *)g_ptr_array_index(unfinished, 0))->id, ==, job_id);
    g_ptr_array_unref(unfinished);

    /* 第二次：同一 job_id 重跑，已完成的条目不重复写库 */
    options.cancel = NULL;
    options.cancel_data = NULL;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_false(stats.cancelled);
    g_assert_cmpuint(stats.imported, ==, 2);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 2);
    g_ptr_array_unref(games);

    unfinished = store_job_list_unfinished(store, &err);
    g_assert_cmpuint(unfinished->len, ==, 0);
    g_ptr_array_unref(unfinished);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 显示名要从末尾逐层剥掉所有可识别后缀：.zip + 内层 ROM 后缀 + 复合后缀，
 * 但名字里不是后缀的点（"Mr. Do" / 版本号）不能误剥。 */
static void test_clean_game_name(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-clean-XXXXXX", NULL);

    /* 单 ROM 文件：内层后缀剥掉 → Sonic，不能剩 Sonic.md */
    touch(src, "Sonic.md");
    /* 复合后缀 p8.png：两层都剥 → celeste */
    touch(src, "celeste.p8.png");
    /* 压缩包名带内层 ROM 后缀：Super Mario.sfc.zip → Super Mario */
    const gchar *inside[] = { "dummy.bin", NULL };
    gchar *zp = g_build_filename(src, "Super Mario.sfc.zip", NULL);
    build_zip(zp, inside);
    g_free(zp);
    /* 名字里的点不是后缀时不能误剥：Mr. Do.zip → Mr. Do */
    const gchar *dummy[] = { "x", NULL };
    zp = g_build_filename(src, "Mr. Do.zip", NULL);
    build_zip(zp, dummy);
    g_free(zp);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);

    g_assert_nonnull(find(plan, "Sonic"));
    g_assert_null(find(plan, "Sonic.md"));
    g_assert_nonnull(find(plan, "celeste"));
    g_assert_null(find(plan, "celeste.p8"));
    g_assert_nonnull(find(plan, "Super Mario"));
    g_assert_null(find(plan, "Super Mario.sfc"));
    g_assert_nonnull(find(plan, "Mr. Do"));
    g_assert_null(find(plan, "Mr. Do."));

    rh_import_plan_free(plan);
    rh_platform_rules_free(rules);
    remove_tree(src);
    g_free(src);
}

/* 同一次导入的不同来源文件内容相同：即使库为空也要提示，并可按「作为
 * 独立游戏」各自导入、保留原文件名，不能自动加 "(2)"。 */
static void test_batch_duplicates(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src, "gb/Alpha/Alpha.gb", "same-batch-content");
    write_file(src, "gb/Beta/Beta.gb", "same-batch-content");

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 2);

    RhStore *store = open_store_at(lib);
    g_assert_cmpint(rh_import_plan_detect_duplicates(plan, store, lib, rules,
                                                     &err), ==, RH_OK);
    g_assert_cmpint(err, ==, RH_OK);

    RhImportPlanEntry *alpha = find(plan, "Alpha");
    RhImportPlanEntry *beta = find(plan, "Beta");
    g_assert_nonnull(alpha);
    g_assert_nonnull(beta);
    g_assert_cmpuint(alpha->dups->len, ==, 0);
    g_assert_cmpuint(beta->dups->len, ==, 1);
    RhImportDup *dup = g_ptr_array_index(beta->dups, 0);
    g_assert_true(dup->from_batch);
    g_assert_null(dup->existing_game_id);
    g_assert_cmpstr(dup->existing_game_dir, ==, "gb/Alpha");
    g_assert_cmpstr(dup->existing_name, ==, "Alpha");
    g_assert_cmpint(dup->action, ==, RH_DUP_IGNORE);

    /* 同批次重复没有库内旧文件，不能覆盖。 */
    g_assert_false(rh_import_dup_set_action(beta, dup->rom_index,
                                            RH_DUP_OVERWRITE));
    g_assert_true(rh_import_dup_set_action(beta, dup->rom_index,
                                           RH_DUP_SEPARATE));

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 2);
    g_assert_cmpuint(stats.skipped, ==, 0);
    gchar *a = g_build_filename(lib, "gb/Alpha/Alpha.gb", NULL);
    gchar *b = g_build_filename(lib, "gb/Beta/Beta.gb", NULL);
    gchar *b2 = g_build_filename(lib, "gb/Beta/Beta (2).gb", NULL);
    g_assert_true(g_file_test(a, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(b, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(b2, G_FILE_TEST_EXISTS));
    g_free(a);
    g_free(b);
    g_free(b2);

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 多碟部分重复：补全到已有游戏只加缺少的碟，并重写原 m3u 包含全部碟。 */
static void test_multidisc_partial_fill(void)
{
    RhPlatformRules *rules = load();
    gchar *src1 = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *src2 = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *src3 = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);
    write_file(src1, "psp/Game (Disc 1).cso", "disc-one");
    write_file(src1, "psp/Game (Disc 2).cso", "disc-two");
    write_file(src2, "psp/Game (Disc 1).cso", "disc-one");
    write_file(src2, "psp/Game (Disc 3).cso", "disc-three");
    write_file(src3, "psp/Game (Disc 1).cso", "disc-one");
    write_file(src3, "psp/Game (Disc 4).cso", "disc-four");

    RhStore *store = open_store_at(lib);
    RhErr err = RH_OK;
    RhImportPlan *first = rh_import_plan_scan(rules, src1, &err);
    g_assert_cmpint(err, ==, RH_OK);
    RhImportExecOptions first_options = {0};
    first_options.root = lib;
    first_options.source_dir = src1;
    first_options.generate_m3u = TRUE;
    RhImportExecStats first_stats;
    g_assert_cmpint(rh_import_execute(store, rules, first, &first_options,
                                      &first_stats), ==, RH_OK);
    g_assert_cmpuint(first_stats.imported, ==, 1);
    rh_import_plan_free(first);

    /* 来源有两张碟，只有 Disc 1 命中已有游戏 → 部分重复。 */
    RhImportPlan *plan = rh_import_plan_scan(rules, src2, &err);
    g_assert_cmpint(err, ==, RH_OK);
    RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, 0);
    g_assert_cmpuint(entry->roms->len, ==, 2);
    g_assert_cmpint(rh_import_plan_detect_duplicates(plan, store, lib, rules,
                                                     &err), ==, RH_OK);
    g_assert_cmpuint(entry->dups->len, ==, 1);

    RhImportDupSet set;
    g_assert_true(rh_import_entry_dup_set(entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_PARTIAL_SAME_GAME);
    g_assert_cmpuint(set.dup_count, ==, 1);
    g_assert_cmpuint(set.rom_total, ==, 2);
    g_assert_nonnull(set.game_id);
    g_assert_cmpstr(set.game_dir, ==, "psp/Game");
    rh_import_dup_set_clear(&set);

    g_assert_false(rh_import_entry_set_dup_action(entry, RH_DUP_MERGE));
    g_assert_false(rh_import_entry_set_dup_action(entry, RH_DUP_OVERWRITE));
    g_assert_true(rh_import_entry_set_dup_action(entry, RH_DUP_FILL));

    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src2;
    options.generate_m3u = TRUE;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    g_assert_cmpuint(stats.dup_ignored, ==, 1);
    gchar *d1 = g_build_filename(lib, "psp/Game/Game (Disc 1).cso", NULL);
    gchar *d2 = g_build_filename(lib, "psp/Game/Game (Disc 2).cso", NULL);
    gchar *d3 = g_build_filename(lib, "psp/Game/Game (Disc 3).cso", NULL);
    gchar *d1b = g_build_filename(lib, "psp/Game/Game (Disc 1) (2).cso", NULL);
    gchar *m3u = g_build_filename(lib, "psp/Game/Game.m3u", NULL);
    g_assert_true(g_file_test(d1, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(d2, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(d3, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(d1b, G_FILE_TEST_EXISTS));
    gchar *content = NULL;
    gsize content_len = 0;
    g_assert_true(g_file_get_contents(m3u, &content, &content_len, NULL));
    g_assert_nonnull(strstr(content, "Game (Disc 1).cso\n"));
    g_assert_nonnull(strstr(content, "Game (Disc 2).cso\n"));
    g_assert_nonnull(strstr(content, "Game (Disc 3).cso\n"));
    g_free(content);
    g_free(m3u);
    g_free(d1b);
    g_free(d3);
    g_free(d2);
    g_free(d1);
    rh_import_plan_free(plan);

    /* 部分重复整套选择跳过：未命中的 Disc 3 也不能导入。 */
    RhImportPlan *skip_plan = rh_import_plan_scan(rules, src3, &err);
    g_assert_cmpint(err, ==, RH_OK);
    RhImportPlanEntry *skip_entry = g_ptr_array_index(skip_plan->entries, 0);
    g_assert_cmpuint(skip_entry->roms->len, ==, 2);
    g_assert_cmpint(rh_import_plan_detect_duplicates(skip_plan, store, lib,
                                                     rules, &err), ==, RH_OK);
    g_assert_true(rh_import_entry_dup_set(skip_entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_PARTIAL_SAME_GAME);
    rh_import_dup_set_clear(&set);
    g_assert_true(rh_import_entry_set_dup_action(skip_entry, RH_DUP_IGNORE));
    RhImportExecOptions skip_options = {0};
    skip_options.root = lib;
    skip_options.source_dir = src3;
    skip_options.generate_m3u = TRUE;
    RhImportExecStats skip_stats;
    g_assert_cmpint(rh_import_execute(store, rules, skip_plan, &skip_options,
                                      &skip_stats), ==, RH_OK);
    g_assert_cmpuint(skip_stats.skipped, ==, 1);
    g_assert_cmpuint(skip_stats.imported, ==, 0);
    gchar *d4 = g_build_filename(lib, "psp/Game/Game (Disc 4).cso", NULL);
    g_assert_false(g_file_test(d4, G_FILE_TEST_EXISTS));
    g_free(d4);
    rh_import_plan_free(skip_plan);

    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src1);
    remove_tree(src2);
    remove_tree(src3);
    remove_tree(lib);
    g_free(src1);
    g_free(src2);
    g_free(src3);
    g_free(lib);
}

/* 多碟整套分类：多个已有目标时禁止归入/覆盖，只允许独立或跳过。 */
static void test_multidisc_dup_set_classification(void)
{
    RhImportPlanEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.roms = g_ptr_array_new_with_free_func(g_free);
    entry.dups = g_ptr_array_new();
    g_ptr_array_add(entry.roms, g_strdup("Game (Disc 1).cso"));
    g_ptr_array_add(entry.roms, g_strdup("Game (Disc 2).cso"));

    RhImportDup d1;
    RhImportDup d2;
    memset(&d1, 0, sizeof d1);
    memset(&d2, 0, sizeof d2);
    d1.rom_index = 0;
    d2.rom_index = 1;
    d1.existing_game_id = (gchar *)"A";
    d1.existing_game_dir = (gchar *)"psp/A";
    d1.existing_name = (gchar *)"A";
    d2.existing_game_id = (gchar *)"B";
    d2.existing_game_dir = (gchar *)"psp/B";
    d2.existing_name = (gchar *)"B";
    g_ptr_array_add(entry.dups, &d1);
    g_ptr_array_add(entry.dups, &d2);

    RhImportDupSet set;
    g_assert_true(rh_import_entry_dup_set(&entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_PARTIAL_MULTI_GAME);
    g_assert_null(set.game_id);
    rh_import_dup_set_clear(&set);
    g_assert_false(rh_import_entry_set_dup_action(&entry, RH_DUP_MERGE));
    g_assert_false(rh_import_entry_set_dup_action(&entry, RH_DUP_FILL));
    g_assert_false(rh_import_entry_set_dup_action(&entry, RH_DUP_OVERWRITE));
    g_assert_true(rh_import_entry_set_dup_action(&entry, RH_DUP_SEPARATE));

    /* 全部命中同一个库内已有游戏：允许覆盖。 */
    d2.existing_game_id = d1.existing_game_id;
    d2.existing_game_dir = d1.existing_game_dir;
    d2.existing_name = d1.existing_name;
    g_assert_true(rh_import_entry_dup_set(&entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_ALL_SAME_GAME);
    g_assert_true(set.has_library_target);
    rh_import_dup_set_clear(&set);
    g_assert_false(rh_import_entry_set_dup_action(&entry, RH_DUP_FILL));
    g_assert_true(rh_import_entry_set_dup_action(&entry, RH_DUP_OVERWRITE));

    /* 同批次目标没有库内旧文件：不能覆盖，但可以归入。 */
    d1.from_batch = TRUE;
    d2.from_batch = TRUE;
    d1.existing_game_id = NULL;
    d2.existing_game_id = NULL;
    g_assert_true(rh_import_entry_dup_set(&entry, &set));
    g_assert_cmpint(set.kind, ==, RH_DUP_SET_ALL_SAME_GAME);
    g_assert_false(set.has_library_target);
    rh_import_dup_set_clear(&set);
    g_assert_false(rh_import_entry_set_dup_action(&entry, RH_DUP_OVERWRITE));
    g_assert_true(rh_import_entry_set_dup_action(&entry, RH_DUP_MERGE));

    g_ptr_array_free(entry.dups, TRUE);
    g_ptr_array_free(entry.roms, TRUE);
}

/* DAT 命中包内 ROM 后，zip 行的整文件 SHA1 仍必须是磁盘 zip 自身的摘要；
 * 否则同 zip 再导入无法被查重识别。 */
static void test_zip_dat_reimport_keeps_whole_hash(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    gchar *zip = g_build_filename(src, "gb", "Tetris (World).zip", NULL);
    gchar *parent = g_path_get_dirname(zip);
    g_mkdir_with_parents(parent, 0755);
    g_free(parent);
    const gchar *members[] = { "Tetris (World).gb", NULL };
    build_zip(zip, members);
    g_free(zip);

    /* 条目内容是 abc：整文件与包内 ROM 的 DAT 摘要都按它填写。 */
    write_file(lib, "zip.dat",
               "<?xml version=\"1.0\"?><datafile>"
               "<header><name>Zip DAT</name></header>"
               "<game name=\"Tetris\"><rom name=\"Tetris (World).gb\" size=\"3\" "
               "crc=\"352441c2\" "
               "sha1=\"a9993e364706816aba3e25717850c26c9cd0d89d\"/>"
               "</game></datafile>");
    RhStore *store = open_store_at(lib);
    gchar *dat_path = g_build_filename(lib, "zip.dat", NULL);
    RhDatImportOptions dat_options = { .platform = "gb" };
    RhDatImportStats dat_stats;
    g_assert_cmpint(rh_dat_import(store, dat_path, &dat_options, &dat_stats),
                    ==, RH_OK);
    g_free(dat_path);

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    RhImportExecOptions options = {0};
    options.root = lib;
    options.source_dir = src;
    options.match_dat = TRUE;
    RhImportExecStats stats;
    g_assert_cmpint(rh_import_execute(store, rules, plan, &options, &stats),
                    ==, RH_OK);
    g_assert_cmpuint(stats.imported, ==, 1);
    rh_import_plan_free(plan);

    RhGameFilter filter = {0};
    GPtrArray *games = store_games_list(store, &filter, &err);
    g_assert_cmpuint(games->len, ==, 1);
    const RhGame *game = g_ptr_array_index(games, 0);
    GPtrArray *roms = store_roms_for_game(store, game->id, &err);
    g_assert_cmpuint(roms->len, ==, 1);
    const RhRomFile *rom = g_ptr_array_index(roms, 0);
    gchar *stored = g_build_filename(lib, game->dir_path, rom->filename, NULL);
    RhHashResult disk_hash;
    RhHashOptions hash_options = { .flags = RH_HASH_CRC32 | RH_HASH_SHA1 };
    g_assert_cmpint(rh_hash_file(stored, &hash_options, &disk_hash), ==, RH_OK);
    g_assert_cmpstr(rom->sha1, ==, disk_hash.sha1);
    g_assert_cmpstr(rom->canon_sha1, ==,
                    "a9993e364706816aba3e25717850c26c9cd0d89d");
    g_free(stored);
    g_ptr_array_unref(roms);
    g_ptr_array_unref(games);

    RhImportPlan *again = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(rh_import_plan_detect_duplicates(again, store, lib, rules,
                                                     &err), ==, RH_OK);
    RhImportPlanEntry *entry = find_entry(again, "Tetris (World)");
    g_assert_nonnull(entry);
    g_assert_cmpuint(entry->dups->len, ==, 1);
    RhImportDup *dup = g_ptr_array_index(entry->dups, 0);
    g_assert_false(dup->from_batch);
    g_assert_cmpstr(dup->existing_filename, ==, "Tetris (World).zip");
    rh_import_plan_free(again);

    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

/* 同批次的单 ROM zip 与解压出的裸 ROM 也是重复，不只识别 zip↔zip。 */
static void test_batch_archive_raw_duplicates(void)
{
    RhPlatformRules *rules = load();
    gchar *src = g_dir_make_tmp("romham-src-XXXXXX", NULL);
    gchar *lib = g_dir_make_tmp("romham-lib-XXXXXX", NULL);

    gchar *zip = g_build_filename(src, "gb", "Alpha", "Alpha.zip", NULL);
    gchar *parent = g_path_get_dirname(zip);
    g_mkdir_with_parents(parent, 0755);
    g_free(parent);
    const gchar *members[] = { "Alpha.gb", NULL };
    build_zip(zip, members); /* 包内与裸文件均为 abc */
    g_free(zip);
    write_file(src, "gb/Beta/Beta.gb", "abc");

    RhErr err = RH_OK;
    RhImportPlan *plan = rh_import_plan_scan(rules, src, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(plan->entries->len, ==, 2);
    RhStore *store = open_store_at(lib);
    g_assert_cmpint(rh_import_plan_detect_duplicates(plan, store, lib, rules,
                                                     &err), ==, RH_OK);

    RhImportPlanEntry *alpha = find_entry(plan, "Alpha");
    RhImportPlanEntry *beta = find_entry(plan, "Beta");
    g_assert_nonnull(alpha);
    g_assert_nonnull(beta);
    g_assert_cmpuint(alpha->dups->len, ==, 0);
    g_assert_cmpuint(beta->dups->len, ==, 1);
    RhImportDup *dup = g_ptr_array_index(beta->dups, 0);
    g_assert_true(dup->from_batch);
    g_assert_cmpstr(dup->existing_filename, ==, "Alpha.zip");

    rh_import_plan_free(plan);
    store_close(store);
    rh_platform_rules_free(rules);
    remove_tree(src);
    remove_tree(lib);
    g_free(src);
    g_free(lib);
}

int main(int argc, char **argv)
{
    rh_test_init(&argc, &argv);
    g_test_add_func("/import/plan-scan", test_plan_scan);
    g_test_add_func("/import/plan-scan-files", test_plan_scan_files);
    g_test_add_func("/import/plan-skips-hidden", test_plan_skips_hidden);
    g_test_add_func("/import/plan-errors", test_plan_errors);
    g_test_add_func("/import/plan-dir-platform-mismatch", test_platform_dir_mismatch);
    g_test_add_func("/import/plan-source-dir-hint", test_plan_source_dir_hint);
    g_test_add_func("/import/plan-multidisc-merge", test_plan_multidisc_merge);
#ifndef _WIN32
    g_test_add_func("/import/gbk-filename", test_gbk_filename);
    g_test_add_func("/import/invalid-filename", test_invalid_filename);
#endif
    g_test_add_func("/import/wide-char-names", test_wide_char_names);
    g_test_add_func("/import/execute", test_execute);
    g_test_add_func("/import/execute-dat-names", test_execute_dat_names);
    g_test_add_func("/import/execute-conflict", test_execute_conflict);
    g_test_add_func("/import/collision-coexist", test_collision_coexist);
    g_test_add_func("/import/attachment-flow", test_attachment_flow);
    g_test_add_func("/import/attachment-media-rom-name",
                    test_attachment_media_rom_name);
    g_test_add_func("/import/collision-overwrite", test_collision_overwrite);
    g_test_add_func("/import/dup-reimport-overwrite", test_dup_reimport_overwrite);
    g_test_add_func("/import/dup-reimport-coexist", test_dup_reimport_coexist);
    g_test_add_func("/import/batch-duplicates", test_batch_duplicates);
    g_test_add_func("/import/batch-archive-raw-duplicates",
                    test_batch_archive_raw_duplicates);
    g_test_add_func("/import/zip-dat-reimport-keeps-whole-hash",
                    test_zip_dat_reimport_keeps_whole_hash);
    g_test_add_func("/import/multidisc-dup-set", test_multidisc_dup_set_classification);
    g_test_add_func("/import/multidisc-partial-fill", test_multidisc_partial_fill);
    g_test_add_func("/import/multidisc-reimport-coexist", test_reimport_multidisc_coexist);
    g_test_add_func("/import/execute-rollback", test_execute_rollback);
    g_test_add_func("/import/execute-cancel", test_execute_cancel);
    g_test_add_func("/import/execute-multidisc", test_execute_multidisc);
    g_test_add_func("/import/scan-archive-branches", test_scan_archive_branches);
    g_test_add_func("/import/patch-bundle", test_patch_bundle);
    g_test_add_func("/import/assign-platform", test_assign_platform);
    g_test_add_func("/import/execute-resume", test_execute_resume);
    g_test_add_func("/import/clean-game-name", test_clean_game_name);
    return g_test_run();
}
