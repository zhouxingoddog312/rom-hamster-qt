#include <glib.h>

#include <glib/gstdio.h>

#include "classify.h"
#include "rh-test-main.h"

#define DATA_FILE RH_TEST_DATA_DIR "/platforms.conf"

static RhPlatformRules *load(void)
{
    RhErr err = RH_ERR_INVALID;
    RhPlatformRules *rules = rh_platform_rules_load(DATA_FILE, &err, NULL);
    g_assert_cmpint(err, ==, RH_OK);
    return rules;
}

static void test_rom(void)
{
    RhPlatformRules *rules = load();

    RhClassifyResult *r = rh_classify_file(rules, "Tetris (World).GB");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ROM);
    g_assert_cmpstr(r->extension, ==, ".gb");
    g_assert_false(r->ambiguous);
    g_assert_cmpuint(r->candidates->len, ==, 1);
    g_assert_cmpstr(((RhPlatform *)g_ptr_array_index(r->candidates, 0))->id, ==, "gb");
    g_assert_null(r->media_kind);
    rh_classify_result_free(r);

    /* .bin 天然二义，必须标记 */
    r = rh_classify_file(rules, "game.bin");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ROM);
    g_assert_true(r->ambiguous);
    g_assert_cmpuint(r->candidates->len, >, 1);
    rh_classify_result_free(r);

    /* 复合后缀优先于媒体后缀 */
    r = rh_classify_file(rules, "celeste.p8.png");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ROM);
    g_assert_cmpuint(r->candidates->len, ==, 1);
    g_assert_cmpstr(((RhPlatform *)g_ptr_array_index(r->candidates, 0))->id, ==, "pico-8");
    rh_classify_result_free(r);

    /* .md 同时出现在 Mega Drive 后缀与 intro 媒体后缀里：按 ROM 算 */
    r = rh_classify_file(rules, "Sonic.md");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ROM);
    g_assert_cmpuint(r->candidates->len, ==, 1);
    g_assert_cmpstr(((RhPlatform *)g_ptr_array_index(r->candidates, 0))->id,
                    ==, "megadrive");
    rh_classify_result_free(r);

    /* .sfc 只属于 snes：satellaview 不再抢 .sfc，否则任何 SFC ROM 都二义 */
    r = rh_classify_file(rules, "Mario.sfc");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ROM);
    g_assert_false(r->ambiguous);
    g_assert_cmpstr(((RhPlatform *)g_ptr_array_index(r->candidates, 0))->id, ==, "snes");
    rh_classify_result_free(r);

    rh_platform_rules_free(rules);
}

static void test_archive_patch_media(void)
{
    RhPlatformRules *rules = load();

    RhClassifyResult *r = rh_classify_file(rules, "collection.zip");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_ARCHIVE);
    g_assert_cmpuint(r->candidates->len, ==, 0);
    rh_classify_result_free(r);

    r = rh_classify_file(rules, "translation.ips");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_PATCH);
    g_assert_nonnull(r->patch_platform);
    rh_classify_result_free(r);

    r = rh_classify_file(rules, "cover.PNG");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_MEDIA);
    g_assert_cmpstr(r->media_kind, ==, "covers");
    rh_classify_result_free(r);

    r = rh_classify_file(rules, "clip.mp4");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_MEDIA);
    g_assert_cmpstr(r->media_kind, ==, "videos");
    rh_classify_result_free(r);

    r = rh_classify_file(rules, "notes.xyz");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_UNKNOWN);
    rh_classify_result_free(r);

    r = rh_classify_file(NULL, "Tetris.gb");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_UNKNOWN);
    g_assert_null(r->extension);
    rh_classify_result_free(r);

    g_assert_null(rh_classify_media_kind(rules, "notes.xyz"));
    g_assert_cmpstr(rh_classify_media_kind(rules, "a.webp"), ==, "covers");

    rh_classify_result_free(NULL);
    rh_platform_rules_free(rules);
}

static RhArchiveClassifyResult *classify_entries(const RhPlatformRules *rules,
                                                 const char *const *names,
                                                 guint count)
{
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < count; i++)
        g_ptr_array_add(paths, g_strdup(names[i]));
    RhArchiveClassifyResult *result = rh_classify_archive(rules, paths);
    g_ptr_array_free(paths, TRUE);
    return result;
}

static void test_archive_branches(void)
{
    RhPlatformRules *rules = load();

    /* PSV：出现 sce_sys/ 或 PCSH* 路径，整体入库 */
    const char *psv[] = { "PCSH00001/sce_sys/param.sfo", "PCSH00001/game.vpk" };
    RhArchiveClassifyResult *r = classify_entries(rules, psv, G_N_ELEMENTS(psv));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_PSV);
    rh_archive_classify_free(r);

    /* 纯补丁包 */
    const char *patches[] = { "fix.ips", "fix.bps" };
    r = classify_entries(rules, patches, G_N_ELEMENTS(patches));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_PATCHES);
    g_assert_cmpuint(r->rom_count, ==, 0);
    rh_archive_classify_free(r);

    /* 街机 ZIP：多个成员后缀命中 [arcade_rom_suffixes] */
    const char *arcade[] = { "sf2.rom", "sf2.bin", "sf2.z80", "readme.txt" };
    r = classify_entries(rules, arcade, G_N_ELEMENTS(arcade));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_ARCADE);
    rh_archive_classify_free(r);

    /* 成员后缀全部无法识别（MAME/Model 3 的 .29/.ic1 分片名）：内容判不出
     * 平台，保持 MIXED 交用户指定；绝不能替用户假设成街机包。 */
    const char *opaque[] = { "ep17658.29", "ep17659.30", "ep17660.31" };
    r = classify_entries(rules, opaque, G_N_ELEMENTS(opaque));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_MIXED);
    g_assert_cmpuint(r->rom_count, ==, 0);
    g_assert_cmpuint(r->unknown_count, ==, 3);
    rh_archive_classify_free(r);

    /* 二义性包：.bin 命中多个平台，候选要一并给出，供“指定平台”框列选项 */
    const char *ambiguous[] = { "game.bin" };
    r = classify_entries(rules, ambiguous, G_N_ELEMENTS(ambiguous));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_AMBIGUOUS);
    g_assert_true(r->ambiguous);
    g_assert_cmpuint(r->candidates->len, >, 1);
    rh_archive_classify_free(r);

    /* 单 ROM 包：平台可从内部条目唯一确定 */
    const char *single[] = { "Tetris (World).gb" };
    r = classify_entries(rules, single, G_N_ELEMENTS(single));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_SINGLE_ROM);
    g_assert_cmpstr(r->platform, ==, "gb");
    rh_archive_classify_free(r);

    /* 单 ROM 包 + readme 之类未知杂项：仍按单 ROM 包定平台，不退回问用户 */
    const char *single_with_readme[] = { "Sonic.md", "release.nfo" };
    r = classify_entries(rules, single_with_readme,
                         G_N_ELEMENTS(single_with_readme));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_SINGLE_ROM);
    g_assert_cmpstr(r->platform, ==, "megadrive");
    rh_archive_classify_free(r);

    /* 单 .sfc 压缩包：snes 唯一，不再算二义 */
    const char *sfc[] = { "Mario.sfc" };
    r = classify_entries(rules, sfc, G_N_ELEMENTS(sfc));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_SINGLE_ROM);
    g_assert_cmpstr(r->platform, ==, "snes");
    rh_archive_classify_free(r);

    /* 混合包：ROM 与媒体同包 */
    const char *mixed[] = { "Tetris (World).gb", "cover.png" };
    r = classify_entries(rules, mixed, G_N_ELEMENTS(mixed));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_MIXED);
    rh_archive_classify_free(r);

    /* 目录条目不参与计数 */
    const char *with_dirs[] = { "gfx/", "gfx/Tetris (World).gb" };
    r = classify_entries(rules, with_dirs, G_N_ELEMENTS(with_dirs));
    g_assert_cmpint(r->branch, ==, RH_ARCHIVE_SINGLE_ROM);
    rh_archive_classify_free(r);

    rh_platform_rules_free(rules);
}

/* 配置编辑器依赖「出错能定位到行」：坏行必须报错并带行号，
 * spec_version 接受 1.x.y（版本号与程序版本无关）。 */
static void test_platform_errors(void)
{
    gchar *dir = g_dir_make_tmp("rh-platform-XXXXXX", NULL);
    g_assert_nonnull(dir);

    gchar *good = g_build_filename(dir, "good.conf", NULL);
    const gchar *good_text = "[meta]\nspec_version=1.0.0\n\n"
                             "[platform_extensions]\n"
                             "nes:.nes;compress_supported=true;"
                             "recommended_format=zip;arcade=false;"
                             "patch_formats=;ambiguous_formats=;aliases=nes\n";
    g_assert_true(g_file_set_contents(good, good_text, -1, NULL));
    RhErr err = RH_ERR_INVALID;
    RhPlatformRules *rules = rh_platform_rules_load(good, &err, NULL);
    g_assert_nonnull(rules);
    g_assert_cmpint(rh_platform_rules_version(rules), ==, 1);
    rh_platform_rules_free(rules);

    gchar *bad = g_build_filename(dir, "bad.conf", NULL);
    const gchar *bad_text = "[meta]\nspec_version=1.0.0\n\n"
                            "[platform_extensions]\n"
                            "nes .nes\n";
    g_assert_true(g_file_set_contents(bad, bad_text, -1, NULL));
    gchar *message = NULL;
    rules = rh_platform_rules_load(bad, &err, &message);
    g_assert_null(rules);
    g_assert_cmpint(err, ==, RH_ERR_INVALID);
    g_assert_nonnull(message);
    g_assert_nonnull(g_strstr_len(message, -1, ":5:"));
    g_free(message);
    message = NULL;

    /* 「写得像、其实错了」的输入也必须报错，不能静默通过：
     * 多余冒号、字段名拼错、没有后缀、段名拼错、未知媒体类型、空目录名等。 */
    static const struct { const gchar *text; const gchar *needle; } bad_cases[] = {
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\n"
          "nes:::.nes;.unf\n", "::.nes" },
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\n"
          "nes:compress_supported=true\n", "ROM" },
        { "[meta]\nspec_version=1.0.0\n[platform_extension]\n"
          "nes:.nes\n", "[platform_extension]" },
        { "[meta]\nspec_versoin=1.0.0\n[platform_extensions]\n"
          "nes:.nes\n", "spec_versoin" },
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\nnes:.nes\n"
          "[media_suffix_rules]\ncovrs=.png\n", "covrs" },
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\nnes:.nes\n"
          "[media_suffix_rules]\ncovers=jpg;png\n", "covers" },
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\nnes:.nes\n"
          "[media_type_dirs]\ncovers=\n", "covers" },
        { "[meta]\nspec_version=1.0.0\n[platform_extensions]\nnes:.nes\n"
          "[archive_extensions]\nzip;rar\n", "zip;rar" },
    };
    for (guint c = 0; c < G_N_ELEMENTS(bad_cases); c++) {
        g_assert_true(g_file_set_contents(bad, bad_cases[c].text, -1, NULL));
        rules = rh_platform_rules_load(bad, &err, &message);
        g_assert_null(rules);
        g_assert_cmpint(err, ==, RH_ERR_INVALID);
        g_assert_nonnull(message);
        g_assert_nonnull(g_strstr_len(message, -1, bad_cases[c].needle));
        g_free(message);
        message = NULL;
    }

    g_unlink(bad);

    /* 未知字段不阻断加载，但要留下带行号的警告并猜出正确写法。 */
    const gchar *typo_text = "[meta]\nspec_version=1.0.0\n"
                             "[platform_extensions]\n"
                             "nes:.nes;compress_suported=true\n";
    g_assert_true(g_file_set_contents(bad, typo_text, -1, NULL));
    rules = rh_platform_rules_load(bad, &err, &message);
    g_assert_nonnull(rules);
    g_assert_null(message);
    const GPtrArray *warnings = rh_platform_rules_warnings(rules);
    g_assert_nonnull(warnings);
    g_assert_cmpuint(warnings->len, ==, 1);
    const gchar *warning = g_ptr_array_index(warnings, 0);
    g_assert_nonnull(g_strstr_len(warning, -1, ":4:"));
    g_assert_nonnull(g_strstr_len(warning, -1, "compress_suported"));
    g_assert_nonnull(g_strstr_len(warning, -1, "compress_supported"));
    rh_platform_rules_free(rules);
    g_unlink(good);
    g_free(bad);
    g_free(good);
    g_rmdir(dir);
    g_free(dir);
}

static void test_media_suffix_table(void)
{
    RhPlatformRules *rules = load();

    /* 后缀表同时喂给导入分类与详情页文件过滤器：覆盖常见格式 */
    const GPtrArray *covers = rh_platform_media_suffixes(rules, "covers");
    g_assert_nonnull(covers);
    g_assert_true(rh_platform_media_suffix_allowed(rules, "covers", "a.png"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "covers", "a.gif"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "screenshots", "a.bmp"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "videos", "a.mkv"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "videos", "a.m4v"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "intro", "a.txt"));
    g_assert_true(rh_platform_media_suffix_allowed(rules, "patcher_generic", "a.ips"));
    g_assert_false(rh_platform_media_suffix_allowed(rules, "videos", "a.png"));
    g_assert_null(rh_platform_media_suffixes(rules, "no-such-kind"));

    RhClassifyResult *r = rh_classify_file(rules, "cover.gif");
    g_assert_cmpint(r->kind, ==, RH_CLASSIFY_MEDIA);
    rh_classify_result_free(r);

    rh_platform_rules_free(rules);
}

int main(int argc, char **argv)
{
    rh_test_init(&argc, &argv);
    g_test_add_func("/classify/rom", test_rom);
    g_test_add_func("/classify/archive-patch-media", test_archive_patch_media);
    g_test_add_func("/classify/archive-branches", test_archive_branches);
    g_test_add_func("/classify/media-suffix-table", test_media_suffix_table);
    g_test_add_func("/classify/platform-errors", test_platform_errors);
    return g_test_run();
}
