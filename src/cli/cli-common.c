#include "cli-common.h"

#include <glib.h>

#include "i18n.h"

void rh_cli_print(FILE *stream, const char *text)
{
    if (text == NULL)
        return;
    fputs(text, stream);
    fflush(stream);
}

gboolean rh_cli_option_context_parse(GOptionContext *ctx, gint *argc,
                                     gchar ***argv, GError **error)
{
#ifdef _WIN32
    /* main() 已从 UTF-16 命令行重建 UTF-8 argv；parse_strv 让 GOption 原样
     * 读取字符串/文件名，不再按系统 ACP（中文系统为 GBK）转换一次。 */
    if (!g_option_context_parse_strv(ctx, argv, error))
        return FALSE;
    *argc = (gint)g_strv_length(*argv);
    return TRUE;
#else
    return g_option_context_parse(ctx, argc, argv, error);
#endif
}

char *rh_cli_default_db(void)
{
    const char *env = g_getenv("ROM_HAMSTER_DB");
    if (env != NULL && env[0] != '\0')
        return g_strdup(env);
    return g_strdup("romhamster.db");
}

char *rh_cli_format_int64(gint64 value)
{
    return g_strdup_printf("%" G_GINT64_FORMAT, value);
}

RhStore *rh_cli_open_store(const char *db, RhErr *out_err)
{
    RhErr err = RH_OK;
    RhStore *store = store_open(db, &err);
    if (store == NULL) {
        gchar *message = g_strdup_printf(_("Cannot open database %s: %s\n"), db,
                                         rh_err_str(err));
        rh_cli_print(stderr, message);
        g_free(message);
    }
    if (out_err != NULL)
        *out_err = err;
    return store;
}

int rh_cli_error(const char *message)
{
    gchar *line = g_strdup_printf("%s\n", message);
    rh_cli_print(stderr, line);
    g_free(line);
    return 1;
}
