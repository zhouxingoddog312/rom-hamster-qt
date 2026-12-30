/*
 * rh-test-main.h —— 测试入口的统一初始化
 *
 * Windows 下 argv 是 ANSI/GBK；GLib 的 g_test_init 会据当前目录/argv[0] 推测
 * G_TEST_SRCDIR / G_TEST_BUILDDIR 并调用 g_setenv，非 UTF-8 值会触发
 * "g_setenv: assertion 'g_utf8_validate (value, -1, NULL)' failed"。
 * 这里先把参数转成 UTF-8，并预先写入 UTF-8 的目录变量，避免走到 GLib 的推测分支。
 */
#ifndef RH_TEST_MAIN_H
#define RH_TEST_MAIN_H

#include <stdlib.h>

#include <glib.h>
#include <glib/gstdio.h>

#include "rh-path.h"

/* 退出时清掉本次运行用的临时 DAT 缓存目录。 */
static inline void rh_test_dat_cache_cleanup(void) G_GNUC_UNUSED;
static inline void rh_test_dat_cache_cleanup(void)
{
    const char *dir = g_getenv("ROM_HAMSTER_DAT_DIR");
    if (dir == NULL)
        return;
    GDir *d = g_dir_open(dir, 0, NULL);
    if (d != NULL) {
        const gchar *name;
        while ((name = g_dir_read_name(d)) != NULL) {
            gchar *path = g_build_filename(dir, name, NULL);
            g_remove(path);
            g_free(path);
        }
        g_dir_close(d);
    }
    g_rmdir(dir);
}

static inline void rh_test_init(int *argc, char ***argv)
{
#ifdef _WIN32
    for (int i = 0; i < *argc; i++) {
        char *utf8 = rh_path_utf8_from_native((*argv)[i]);
        if (utf8 != NULL)
            (*argv)[i] = utf8;
    }

    char *cwd = rh_path_current_dir();
    if (cwd != NULL) {
        if (g_getenv("G_TEST_SRCDIR") == NULL)
            g_setenv("G_TEST_SRCDIR", cwd, TRUE);
        if (g_getenv("G_TEST_BUILDDIR") == NULL)
            g_setenv("G_TEST_BUILDDIR", cwd, TRUE);
        g_free(cwd);
    }
#endif

    g_test_init(argc, argv, NULL);

    /*
     * DAT 导入会把文件归档进缓存目录（rh_path_dat_cache_dir）。测试必须用
     * 临时目录，否则会往用户真实的 %LOCALAPPDATA%\rom-hamster\dats 里塞文件。
     */
    if (g_getenv("ROM_HAMSTER_DAT_DIR") == NULL) {
        gchar *dir = g_build_filename(g_get_tmp_dir(),
                                      "romham-dat-cache-XXXXXX", NULL);
        if (g_mkdtemp(dir) != NULL) {
            g_setenv("ROM_HAMSTER_DAT_DIR", dir, TRUE);
            atexit(rh_test_dat_cache_cleanup);
        }
        g_free(dir);
    }
}

#endif /* RH_TEST_MAIN_H */
