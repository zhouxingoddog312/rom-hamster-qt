#include <stdio.h>
#include <string.h>

#include <glib.h>

#include "cli-common.h"
#include "i18n.h"
#include "rh-path.h"
#include "rh-version.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

static gboolean opt_version = FALSE;

int rh_cmd_list(int argc, char **argv);
int rh_cmd_show(int argc, char **argv);
int rh_cmd_delete(int argc, char **argv);
int rh_cmd_edit(int argc, char **argv);
int rh_cmd_stats(int argc, char **argv);
int rh_cmd_export(int argc, char **argv);
int rh_cmd_dat(int argc, char **argv);
int rh_cmd_dedup(int argc, char **argv);
int rh_cmd_trash(int argc, char **argv);

static void print_utf8(FILE *stream, const char *text);

static void print_help(const char *program)
{
    gchar *text = g_strdup_printf(
        _("Usage: %s <command> [options]\n"
          "\n"
          "Commands:\n"
          "  list     Search games (13 filters, 4 sort orders)\n"
          "  show     Show game details as plain text\n"
          "  edit     Edit game metadata\n"
          "  delete   Delete a game record (optionally move its files to the recycle bin)\n"
          "  stats    Library statistics\n"
          "  export   Export a manifest for a front-end\n"
          "  dat      Import, fetch and inspect DAT indexes\n"
          "  dedup    Find duplicate ROM/media files\n"
          "  trash    List, restore or empty the library recycle bin\n"
          "  help     Show this help\n"
          "  version  Show version information\n"
          "\n"
          "Run \"%s <command> --help\" for command options.\n"),
        program, program);
    print_utf8(stdout, text);
    print_utf8(stdout, "Contact: zhouxin312@qq.com\n");
    g_free(text);
}

/* g_print()/g_printerr() end up in GLib's g_fputs() (glib/gprint.c), which
 * converts UTF-8 to the charset of the *current* locale whenever the stream
 * is a terminal, falling back to '?' for characters that charset cannot
 * represent. rh_i18n_init() only touches LC_MESSAGES, so LC_CTYPE stays "C"
 * (ASCII) and every CJK character would become '?' on a terminal. Piped
 * output skips that branch and stays UTF-8, i.e. the same command printed
 * different bytes depending on whether stdout was a terminal.
 *
 * The CLI always emits UTF-8 (ARCHITECTURE.md 15), so write the bytes as-is. */
static void print_utf8(FILE *stream, const char *text)
{
    fputs(text, stream);
    fflush(stream);
}

/* g_log() 的默认写入器同样会把 UTF-8 转成 LC_CTYPE 的字符集（同上的原因），
 * 核心层的诊断文案是中文，在 "C" locale 下会变成 '?'。这里直接写 UTF-8。 */
static const char *log_level_name(GLogLevelFlags level)
{
    switch (level & G_LOG_LEVEL_MASK) {
    case G_LOG_LEVEL_ERROR:    return "ERROR";
    case G_LOG_LEVEL_CRITICAL: return "CRITICAL";
    case G_LOG_LEVEL_WARNING:  return "WARNING";
    case G_LOG_LEVEL_MESSAGE:  return "MESSAGE";
    case G_LOG_LEVEL_INFO:     return "INFO";
    case G_LOG_LEVEL_DEBUG:    return "DEBUG";
    default:                   return "LOG";
    }
}

static GLogWriterOutput cli_log_writer(GLogLevelFlags level,
                                       const GLogField *fields, gsize n_fields,
                                       gpointer user_data)
{
    (void)user_data;
    const char *domain = NULL;
    const char *message = NULL;
    gsize length = (gsize)-1;
    for (gsize i = 0; i < n_fields; i++) {
        if (g_strcmp0(fields[i].key, "GLIB_DOMAIN") == 0) {
            domain = fields[i].value;
        } else if (g_strcmp0(fields[i].key, "MESSAGE") == 0) {
            message = fields[i].value;
            length = fields[i].length;
        }
    }
    if (message == NULL)
        message = "";
    if (length == (gsize)-1)
        length = strlen(message);

    GString *line = g_string_new(NULL);
    if (domain != NULL)
        g_string_append_printf(line, "%s-", domain);
    g_string_append_printf(line, "%s: ", log_level_name(level));
    g_string_append_len(line, message, (gssize)length);
    g_string_append_c(line, '\n');
    print_utf8(stderr, line->str);
    g_string_free(line, TRUE);
    return G_LOG_WRITER_HANDLED;
}

static void print_version(void)
{
    print_utf8(stdout, RH_PROJECT_NAME " " RH_VERSION "\n");
    gchar *line = g_strdup_printf("%s%s\n", _("Repository: "), RH_REPO_URL);
    print_utf8(stdout, line);
    g_free(line);
    line = g_strdup_printf("%s%s\n", _("Report issues: "), RH_ISSUES_URL);
    print_utf8(stdout, line);
    g_free(line);
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    /* Raw UTF-8 bytes are written below, so the console must decode them as
     * UTF-8. Without this the console uses its legacy code page (437/936) and
     * shows mojibake, while redirected output would still be correct UTF-8. */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    rh_i18n_init();
    g_log_set_writer_func(cli_log_writer, NULL, NULL);

    /* Windows 下 CRT 交给 main() 的 argv 已按 ANSI 代码页（中文系统为 GBK）
     * 转换过，mingw 不同配置下还可能已是 UTF-8，两种都不可靠（§15）。直接从
     * 真实的 UTF-16 命令行重建 argv，绕开 CRT 的转换，保证中文路径正确到达
     * GLib 与后续路径处理。 */
#ifdef _WIN32
    {
        int wargc = 0;
        wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (wargv != NULL) {
            char **new_argv = g_new0(char *, (gsize)wargc + 1);
            for (int i = 0; i < wargc; i++)
                new_argv[i] = rh_path_from_wide(wargv[i]);
            new_argv[wargc] = NULL;
            LocalFree(wargv);
            argc = wargc;
            argv = new_argv;
        }
    }
#endif

    GOptionEntry entries[] = {
        { "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
          N_("Show version information and exit"), NULL },
        { NULL, 0, 0, 0, 0, NULL, NULL }
    };

    GOptionContext *option_ctx = g_option_context_new(_("- ROM library manager"));
    g_option_context_add_main_entries(option_ctx, entries, NULL);
    /* 让 GLib 用同一个翻译域处理 N_() 标记的选项说明 */
    g_option_context_set_translation_domain(option_ctx, GETTEXT_PACKAGE);
    /* 遇到第一个非选项参数（子命令）就停止解析，选项交给子命令处理 */
    g_option_context_set_strict_posix(option_ctx, TRUE);

    GError *error = NULL;
    if (!rh_cli_option_context_parse(option_ctx, &argc, &argv, &error)) {
        fprintf(stderr, "%s: %s\n", RH_PROJECT_NAME, error->message);
        g_error_free(error);
        g_option_context_free(option_ctx);
        return 2;
    }
    g_option_context_free(option_ctx);

    if (opt_version) {
        print_version();
        return 0;
    }

    /* 子命令分发；argv[0] 仍是程序名，子命令参数从 argv+1 开始 */
    if (argc < 2) {
        print_help(argv[0]);
        return 2;
    }

    const char *command = argv[1];
    int sub_argc = argc - 1;
    char **sub_argv = argv + 1;

    if (strcmp(command, "list") == 0 || strcmp(command, "search") == 0)
        return rh_cmd_list(sub_argc, sub_argv);
    if (strcmp(command, "show") == 0)
        return rh_cmd_show(sub_argc, sub_argv);
    if (strcmp(command, "edit") == 0)
        return rh_cmd_edit(sub_argc, sub_argv);
    if (strcmp(command, "delete") == 0)
        return rh_cmd_delete(sub_argc, sub_argv);
    if (strcmp(command, "stats") == 0)
        return rh_cmd_stats(sub_argc, sub_argv);
    if (strcmp(command, "export") == 0)
        return rh_cmd_export(sub_argc, sub_argv);
    if (strcmp(command, "dat") == 0)
        return rh_cmd_dat(sub_argc, sub_argv);
    if (strcmp(command, "dedup") == 0)
        return rh_cmd_dedup(sub_argc, sub_argv);
    if (strcmp(command, "trash") == 0)
        return rh_cmd_trash(sub_argc, sub_argv);
    if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0 ||
        strcmp(command, "-h") == 0) {
        print_help(argv[0]);
        return 0;
    }
    if (strcmp(command, "version") == 0) {
        print_version();
        return 0;
    }

    gchar *message = g_strdup_printf(_("Unknown command: %s (see 'help' for usage)\n"),
                                     command);
    print_utf8(stderr, message);
    g_free(message);
    return 2;
}
