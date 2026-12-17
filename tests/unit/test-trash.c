#include <string.h>

#include <glib.h>
#include <glib/gstdio.h>

#include "store.h"
#include "trash.h"

typedef struct {
    gchar *root;
    gchar *db_path;
    RhStore *store;
} Fixture;

static void fixture_setup(Fixture *fx)
{
    fx->root = g_dir_make_tmp("romham-trash-XXXXXX", NULL);
    g_assert_nonnull(fx->root);
    fx->db_path = g_build_filename(fx->root, "romhamster.db", NULL);
    RhErr err = RH_ERR_INVALID;
    fx->store = store_open(fx->db_path, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(fx->store);
}

static void fixture_teardown(Fixture *fx)
{
    if (fx->store != NULL)
        store_close(fx->store);
    /* 测试目录内容简单，逐个清理即可。 */
    gchar *game_dir = g_build_filename(fx->root, "nes", "Game", NULL);
    GDir *dir = g_dir_open(game_dir, 0, NULL);
    if (dir != NULL) {
        const gchar *name = NULL;
        while ((name = g_dir_read_name(dir)) != NULL) {
            gchar *file = g_build_filename(game_dir, name, NULL);
            g_remove(file);
            g_free(file);
        }
        g_dir_close(dir);
    }
    g_rmdir(game_dir);
    gchar *nes = g_build_filename(fx->root, "nes", NULL);
    g_rmdir(nes);
    g_remove(fx->db_path);
    g_rmdir(fx->root);
    g_free(game_dir);
    g_free(nes);
    g_free(fx->db_path);
    g_free(fx->root);
}

static void add_game(Fixture *fx, const gchar *rom_name, const gchar *content)
{
    gchar *game_dir = g_build_filename(fx->root, "nes", "Game", NULL);
    g_assert_cmpint(g_mkdir_with_parents(game_dir, 0755), ==, 0);
    gchar *rom_path = g_build_filename(game_dir, rom_name, NULL);
    g_assert_true(g_file_set_contents(rom_path, content, -1, NULL));
    g_free(rom_path);
    g_free(game_dir);

    RhGame *game = rh_game_new();
    game->id = g_strdup("game0001");
    game->platform = g_strdup("nes");
    game->name = g_strdup("Game");
    game->dir_path = g_strdup("nes/Game");

    RhRomFile *rom = rh_rom_file_new();
    rom->filename = g_strdup(rom_name);
    rom->has_size = TRUE;
    rom->size = (gint64)strlen(content);
    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    g_ptr_array_add(roms, rom);

    g_assert_cmpint(store_game_insert(fx->store, game, roms, NULL, NULL),
                    ==, RH_OK);
    rh_game_free(game);
    g_ptr_array_unref(roms);
}

static void add_media(Fixture *fx, const gchar *game_id, const gchar *dir_path,
                      const gchar *kind, const gchar *filename,
                      const gchar *content)
{
    gchar *dir = g_build_filename(fx->root, dir_path, NULL);
    gchar *path = g_build_filename(dir, filename, NULL);
    gchar *parent = g_path_get_dirname(path);
    g_assert_cmpint(g_mkdir_with_parents(parent, 0755), ==, 0);
    g_assert_true(g_file_set_contents(path, content, -1, NULL));
    g_free(parent);
    g_free(path);

    RhErr err = RH_OK;
    RhGame *game = store_game_get(fx->store, game_id, &err);
    g_assert_nonnull(game);
    RhMediaFile *media = rh_media_file_new();
    media->kind = g_strdup(kind);
    media->filename = g_strdup(filename);
    media->has_size = TRUE;
    media->size = (gint64)strlen(content);
    GPtrArray *media_arr = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    g_ptr_array_add(media_arr, media);
    g_assert_cmpint(store_game_append_media(fx->store, game, media_arr), ==, RH_OK);
    g_ptr_array_unref(media_arr);
    rh_game_free(game);
    g_free(dir);
}

static gboolean file_exists(Fixture *fx, const gchar *name)
{
    gchar *path = g_build_filename(fx->root, "nes", "Game", name, NULL);
    gboolean exists = g_file_test(path, G_FILE_TEST_EXISTS);
    g_free(path);
    return exists;
}

static GPtrArray *list_trash(Fixture *fx)
{
    RhErr err = RH_ERR_INVALID;
    GPtrArray *items = rh_trash_list(fx->store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(items);
    return items;
}

static void test_trash_game_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);
    add_game(&fx, "a.nes", "abcd");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_game(fx.store, fx.root, "game0001", &trash_id),
                    ==, RH_OK);
    g_assert_nonnull(trash_id);
    g_assert_false(file_exists(&fx, "a.nes"));
    g_assert_null(store_game_get(fx.store, "game0001", NULL));

    GPtrArray *items = list_trash(&fx);
    g_assert_cmpuint(items->len, ==, 1);
    g_assert_cmpstr(((RhTrashItem *)g_ptr_array_index(items, 0))->kind, ==, "game");
    g_ptr_array_unref(items);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL), ==, RH_OK);
    g_assert_true(file_exists(&fx, "a.nes"));

    RhErr err = RH_ERR_INVALID;
    RhGame *game = store_game_get(fx.store, "game0001", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(game);
    rh_game_free(game);

    items = list_trash(&fx);
    g_assert_cmpuint(items->len, ==, 0);
    g_ptr_array_unref(items);

    g_free(trash_id);
    fixture_teardown(&fx);
}

static void test_trash_file_last_restores_game(void)
{
    Fixture fx;
    fixture_setup(&fx);
    add_game(&fx, "b.nes", "wxyz");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "nes/Game", "b.nes", NULL,
                                  &trash_id), ==, RH_OK);
    g_assert_nonnull(trash_id);
    g_assert_false(file_exists(&fx, "b.nes"));
    /* 最后一个文件被删后游戏记录一并清理。 */
    g_assert_null(store_game_get(fx.store, "game0001", NULL));

    GPtrArray *items = list_trash(&fx);
    g_assert_cmpuint(items->len, ==, 1);
    RhTrashItem *item = g_ptr_array_index(items, 0);
    g_assert_cmpstr(item->kind, ==, "file");
    g_assert_true(item->has_game_snapshot);
    g_ptr_array_unref(items);

    /* 还原时游戏记录与文件都要回来。 */
    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL), ==, RH_OK);
    g_assert_true(file_exists(&fx, "b.nes"));
    RhGame *game = store_game_get(fx.store, "game0001", NULL);
    g_assert_nonnull(game);
    rh_game_free(game);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 删除一条媒体记录（B）后还原：文件与媒体行都要回来。 */
static void test_trash_media_record_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);
    add_game(&fx, "a.nes", "abcd");
    add_media(&fx, "game0001", "nes/Game", "covers", "covers/Goal.png",
              "cover-data");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "nes/Game",
                                  "covers/Goal.png", "covers", &trash_id),
                    ==, RH_OK);
    g_assert_nonnull(trash_id);

    RhErr err = RH_OK;
    GPtrArray *media = store_media_for_game(fx.store, "game0001", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 0);
    g_ptr_array_unref(media);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL),
                    ==, RH_OK);
    media = store_media_for_game(fx.store, "game0001", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 1);
    const RhMediaFile *m = g_ptr_array_index(media, 0);
    g_assert_cmpstr(m->filename, ==, "covers/Goal.png");
    g_ptr_array_unref(media);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 纯媒体游戏删除唯一媒体（B）→ 游戏记录被清理；还原后游戏与媒体行都要回来。 */
static void test_trash_media_only_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);

    RhGame *game = rh_game_new();
    game->id = g_strdup("media001");
    game->platform = g_strdup("3do");
    game->name = g_strdup("龙之呼吸");
    game->dir_path = g_strdup("3do/龙之呼吸");
    g_assert_cmpint(store_game_insert(fx.store, game, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(game);
    add_media(&fx, "media001", "3do/龙之呼吸", "covers", "covers/龙之呼吸.png",
              "cover-data");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "3do/龙之呼吸",
                                  "covers/龙之呼吸.png", "covers", &trash_id),
                    ==, RH_OK);
    g_assert_nonnull(trash_id);
    g_assert_null(store_game_get(fx.store, "media001", NULL));

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL),
                    ==, RH_OK);
    RhErr err = RH_OK;
    RhGame *restored = store_game_get(fx.store, "media001", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(restored);
    rh_game_free(restored);

    GPtrArray *media = store_media_for_game(fx.store, "media001", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 1);
    g_ptr_array_unref(media);

    gchar *path = g_build_filename(fx.root, "3do", "龙之呼吸", "covers",
                                   "龙之呼吸.png", NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 纯媒体游戏有两张封面，删其中一张（B）再还原：两张都要在。 */
static void test_trash_media_two_covers_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);

    RhGame *game = rh_game_new();
    game->id = g_strdup("media002");
    game->platform = g_strdup("3do");
    game->name = g_strdup("龙之呼吸");
    game->dir_path = g_strdup("3do/龙之呼吸");
    g_assert_cmpint(store_game_insert(fx.store, game, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(game);
    add_media(&fx, "media002", "3do/龙之呼吸", "covers", "covers/123吸.png",
              "cover-a");
    add_media(&fx, "media002", "3do/龙之呼吸", "covers", "covers/龙之呼吸.png",
              "cover-b");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "3do/龙之呼吸",
                                  "covers/龙之呼吸.png", "covers", &trash_id),
                    ==, RH_OK);
    g_assert_nonnull(trash_id);

    RhErr err = RH_OK;
    GPtrArray *media = store_media_for_game(fx.store, "media002", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 1);
    g_ptr_array_unref(media);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL),
                    ==, RH_OK);
    media = store_media_for_game(fx.store, "media002", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 2);
    g_ptr_array_unref(media);

    gchar *path = g_build_filename(fx.root, "3do", "龙之呼吸", "covers",
                                   "龙之呼吸.png", NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 还原时目标同名：媒体要保持 covers/ 子目录前缀，文件与记录同名。 */
static void test_trash_media_restore_conflict(void)
{
    Fixture fx;
    fixture_setup(&fx);

    RhGame *game = rh_game_new();
    game->id = g_strdup("media003");
    game->platform = g_strdup("3do");
    game->name = g_strdup("龙之呼吸");
    game->dir_path = g_strdup("3do/龙之呼吸");
    g_assert_cmpint(store_game_insert(fx.store, game, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(game);
    add_media(&fx, "media003", "3do/龙之呼吸", "covers", "covers/龙之呼吸.png",
              "cover-data");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "3do/龙之呼吸",
                                  "covers/龙之呼吸.png", "covers", &trash_id),
                    ==, RH_OK);
    g_assert_nonnull(trash_id);

    /* 还原前原位置又出现同名文件。 */
    gchar *original = g_build_filename(fx.root, "3do", "龙之呼吸", "covers",
                                       "龙之呼吸.png", NULL);
    g_assert_true(g_file_set_contents(original, "other", -1, NULL));
    g_free(original);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL),
                    ==, RH_OK);

    RhErr err = RH_OK;
    GPtrArray *media = store_media_for_game(fx.store, "media003", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 1);
    const RhMediaFile *m = g_ptr_array_index(media, 0);
    g_assert_cmpstr(m->filename, ==, "covers/龙之呼吸 (2).png");
    g_ptr_array_unref(media);

    gchar *restored = g_build_filename(fx.root, "3do", "龙之呼吸", "covers",
                                       "龙之呼吸 (2).png", NULL);
    g_assert_true(g_file_test(restored, G_FILE_TEST_EXISTS));
    g_free(restored);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 移入回收库（A，保留记录）后还原：记录本来就在，文件回原位。 */
static void test_trash_media_park_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);
    add_game(&fx, "a.nes", "abcd");
    add_media(&fx, "game0001", "nes/Game", "covers", "covers/Goal.png",
              "cover-data");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_discard_file(fx.store, fx.root, "nes/Game",
                                          "covers/Goal.png", "covers"),
                    ==, RH_OK);

    RhErr err = RH_OK;
    GPtrArray *items = rh_trash_list(fx.store, &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(items->len, ==, 1);
    trash_id = g_strdup(((RhTrashItem *)g_ptr_array_index(items, 0))->id);
    g_ptr_array_unref(items);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, trash_id, NULL),
                    ==, RH_OK);
    gchar *path = g_build_filename(fx.root, "nes", "Game", "covers",
                                   "Goal.png", NULL);
    g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
    g_free(path);

    GPtrArray *media = store_media_for_game(fx.store, "game0001", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 1);
    g_ptr_array_unref(media);

    g_free(trash_id);
    fixture_teardown(&fx);
}

/* 删到最后一个文件时游戏记录被带走；先还原较早的媒体条目（快照里没有
 * 游戏行）应补回游戏并成功，之后再还原带游戏快照的条目也不应报冲突。 */
static void test_trash_orphan_media_restore(void)
{
    Fixture fx;
    fixture_setup(&fx);

    gchar *game_dir = g_build_filename(fx.root, "nes", "Game", NULL);
    g_assert_cmpint(g_mkdir_with_parents(game_dir, 0755), ==, 0);
    g_free(game_dir);

    RhGame *game = rh_game_new();
    game->id = g_strdup("game0001");
    game->platform = g_strdup("nes");
    game->name = g_strdup("Game");
    game->dir_path = g_strdup("nes/Game");
    g_assert_cmpint(store_game_insert(fx.store, game, NULL, NULL, NULL), ==, RH_OK);
    rh_game_free(game);

    add_media(&fx, "game0001", "nes/Game", "covers", "covers/a.png", "one");
    add_media(&fx, "game0001", "nes/Game", "covers", "covers/b.png", "two");

    gchar *id_a = NULL;
    gchar *id_b = NULL;
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "nes/Game",
                                  "covers/a.png", "covers", &id_a),
                    ==, RH_OK);
    g_assert_cmpint(rh_trash_file(fx.store, fx.root, "nes/Game",
                                  "covers/b.png", "covers", &id_b),
                    ==, RH_OK);
    g_assert_null(store_game_get(fx.store, "game0001", NULL));

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, id_a, NULL), ==, RH_OK);

    RhErr err = RH_OK;
    RhGame *recreated = store_game_get(fx.store, "game0001", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_nonnull(recreated);
    rh_game_free(recreated);

    g_assert_cmpint(rh_trash_restore(fx.store, fx.root, id_b, NULL), ==, RH_OK);

    GPtrArray *media = store_media_for_game(fx.store, "game0001", "covers", &err);
    g_assert_cmpint(err, ==, RH_OK);
    g_assert_cmpuint(media->len, ==, 2);
    g_ptr_array_unref(media);

    gchar *a_path = g_build_filename(fx.root, "nes", "Game", "covers", "a.png", NULL);
    gchar *b_path = g_build_filename(fx.root, "nes", "Game", "covers", "b.png", NULL);
    g_assert_true(g_file_test(a_path, G_FILE_TEST_EXISTS));
    g_assert_true(g_file_test(b_path, G_FILE_TEST_EXISTS));
    g_free(a_path);
    g_free(b_path);

    /* 条目目录还原后清理干净。 */
    gchar *item_a = g_build_filename(fx.root, ".trash", id_a, NULL);
    gchar *item_b = g_build_filename(fx.root, ".trash", id_b, NULL);
    g_assert_false(g_file_test(item_a, G_FILE_TEST_EXISTS));
    g_assert_false(g_file_test(item_b, G_FILE_TEST_EXISTS));
    g_free(item_a);
    g_free(item_b);

    g_free(id_a);
    g_free(id_b);
    fixture_teardown(&fx);
}

static void test_trash_purge_and_clear(void)
{
    Fixture fx;
    fixture_setup(&fx);
    add_game(&fx, "c.nes", "1234");

    gchar *trash_id = NULL;
    g_assert_cmpint(rh_trash_game(fx.store, fx.root, "game0001", &trash_id),
                    ==, RH_OK);
    g_assert_cmpint(rh_trash_purge(fx.store, fx.root, trash_id), ==, RH_OK);

    GPtrArray *items = list_trash(&fx);
    g_assert_cmpuint(items->len, ==, 0);
    g_ptr_array_unref(items);

    /* 文件已彻底删除，不是还原回去。 */
    gchar *game_dir = g_build_filename(fx.root, "nes", "Game", NULL);
    g_assert_false(g_file_test(game_dir, G_FILE_TEST_EXISTS));
    g_free(game_dir);

    g_free(trash_id);
    fixture_teardown(&fx);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/trash/game-restore", test_trash_game_restore);
    g_test_add_func("/trash/file-last-restores-game",
                    test_trash_file_last_restores_game);
    g_test_add_func("/trash/media-record-restore",
                    test_trash_media_record_restore);
    g_test_add_func("/trash/media-only-restore", test_trash_media_only_restore);
    g_test_add_func("/trash/media-two-covers-restore",
                    test_trash_media_two_covers_restore);
    g_test_add_func("/trash/media-restore-conflict",
                    test_trash_media_restore_conflict);
    g_test_add_func("/trash/media-park-restore", test_trash_media_park_restore);
    g_test_add_func("/trash/orphan-media-restore", test_trash_orphan_media_restore);
    g_test_add_func("/trash/purge", test_trash_purge_and_clear);
    return g_test_run();
}
