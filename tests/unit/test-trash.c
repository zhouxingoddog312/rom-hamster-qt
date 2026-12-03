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
    g_test_add_func("/trash/purge", test_trash_purge_and_clear);
    return g_test_run();
}
