#include "import.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include <glib/gstdio.h>

#include "classify.h"
#include "dat.h"
#include "dedup.h"
#include "rh-archive.h"
#include "rh-hash.h"
#include "rh-records.h"
#include "rh-str.h"
#include "trash.h"

void rh_import_media_free(RhImportMediaFile *media)
{
    if (media == NULL)
        return;
    g_free(media->kind);
    g_free(media->filename);
    if (media->filename_raw != NULL)
        g_bytes_unref(media->filename_raw);
    g_free(media);
}

void rh_import_entry_free(RhImportPlanEntry *entry)
{
    if (entry == NULL)
        return;
    g_free(entry->source_subdir);
    if (entry->source_subdir_raw != NULL)
        g_bytes_unref(entry->source_subdir_raw);
    g_free(entry->platform);
    g_free(entry->name);
    g_free(entry->game_dir);
    g_free(entry->target_game_id);
    g_free(entry->rom_format);
    g_free(entry->attach_media_kind);
    g_free(entry->attach_target);
    g_ptr_array_free(entry->roms, TRUE);
    g_ptr_array_free(entry->roms_raw, TRUE);
    g_ptr_array_free(entry->media, TRUE);
    g_ptr_array_free(entry->patches, TRUE);
    g_ptr_array_free(entry->patches_raw, TRUE);
    if (entry->platform_candidates != NULL)
        g_ptr_array_free(entry->platform_candidates, TRUE);
    if (entry->dups != NULL)
        g_ptr_array_free(entry->dups, TRUE);
    if (entry->collisions != NULL)
        g_ptr_array_free(entry->collisions, TRUE);
    g_free(entry->dup_set_target_game_id);
    g_free(entry->dup_set_target_game_dir);
    g_free(entry->dup_set_target_game_name);
    g_free(entry);
}

void rh_import_plan_free(RhImportPlan *plan)
{
    if (plan == NULL)
        return;
    g_ptr_array_free(plan->entries, TRUE);
    g_free(plan->source_dir);
    g_free(plan->root_platform);
    g_free(plan);
}

static void import_dup_free_func(gpointer data);

static RhImportPlanEntry *entry_new(const char *subdir, GBytes *subdir_raw,
                                    const char *name)
{
    RhImportPlanEntry *entry = g_new0(RhImportPlanEntry, 1);
    entry->source_subdir = g_strdup(subdir);
    entry->source_subdir_raw = subdir_raw != NULL
        ? g_bytes_ref(subdir_raw) : g_bytes_new("", 0);
    entry->name = g_strdup(name);
    entry->rom_format = g_strdup("raw");
    entry->roms = g_ptr_array_new_with_free_func(g_free);
    entry->roms_raw = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    entry->media = g_ptr_array_new_with_free_func((GDestroyNotify)rh_import_media_free);
    entry->patches = g_ptr_array_new_with_free_func(g_free);
    entry->patches_raw = g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
    entry->dups = g_ptr_array_new_with_free_func(import_dup_free_func);
    return entry;
}

/* 统计未知编码的名字，供计划展示与后续批量修正 */
static void account_name(RhImportPlan *plan, const RhFName *name)
{
    if (name->encoding == RH_FNAME_GB18030)
        plan->guessed_names++;
    else if (name->encoding == RH_FNAME_ESCAPED)
        plan->escaped_names++;
}

/* 目录名是否就是媒体目录（covers/screenshots/...） */
static const gchar *media_dir_kind(const RhPlatformRules *rules, const char *name)
{
    for (gsize i = 0; i < G_N_ELEMENTS(rh_media_kind_names); i++) {
        const gchar *kind = rh_media_kind_names[i];
        const gchar *dir = rh_platform_media_dir(rules, kind);
        if (dir != NULL && g_strcmp0(dir, name) == 0)
            return kind;
    }
    return NULL;
}

/* 隐藏项：以 '.' 开头（含 .trash 之类），导入扫描一律跳过。 */
static gboolean fname_is_hidden(const RhFName *name)
{
    return name != NULL && name->display != NULL && name->display[0] == '.';
}

/* 扩展名出现在任何平台的补丁后缀里（如 .ips/.pkg/.cia）：单独出现时
 * 既可能是本体也可能是补丁，必须先问用户，不能一律当游戏。 */
static gboolean ext_is_patch_like(const RhPlatformRules *rules,
                                  const char *filename)
{
    gchar *ext = rh_str_extension(filename);
    if (ext == NULL)
        return FALSE;

    gboolean found = FALSE;
    const GPtrArray *all = rh_platform_all(rules);
    for (guint i = 0; i < all->len && !found; i++) {
        const RhPlatform *platform = g_ptr_array_index(all, i);
        for (guint k = 0; k < platform->patch_formats->len; k++) {
            if (g_strcmp0(g_ptr_array_index(platform->patch_formats, k), ext) == 0) {
                found = TRUE;
                break;
            }
        }
    }
    g_free(ext);
    return found;
}

/* 标记“游戏本体 or 补丁/媒体”待判定条目。 */
static void mark_attach_decision(RhImportPlan *plan, RhImportPlanEntry *entry,
                                 const gchar *suggested_media_kind)
{
    entry->needs_attach_decision = TRUE;
    if (suggested_media_kind != NULL) {
        g_free(entry->attach_media_kind);
        entry->attach_media_kind = g_strdup(suggested_media_kind);
    }
    plan->pending_attachments++;
}

/* 把文件归入条目；返回是否已被消费 */
static gchar *container_format_for(const gchar *filename);

/* 目录条目默认 raw，按首个可见文件的容器扩展名纠正（.chd/.cso 等）。 */
static void note_rom_format(RhImportPlanEntry *entry, const gchar *basename)
{
    if (g_strcmp0(entry->rom_format, "raw") != 0)
        return;
    gchar *format = container_format_for(basename);
    if (g_strcmp0(format, "raw") != 0) {
        g_free(entry->rom_format);
        entry->rom_format = format;
    } else {
        g_free(format);
    }
}

static gboolean consume_file(RhImportPlan *plan, RhImportPlanEntry *entry,
                             const RhPlatformRules *rules, const char *rel_path,
                             GBytes *rel_raw, const char *basename)
{
    RhClassifyResult *result = rh_classify_file(rules, basename);
    gboolean consumed = TRUE;

    switch (result->kind) {
    case RH_CLASSIFY_ROM:
        g_ptr_array_add(entry->roms, g_strdup(rel_path));
        g_ptr_array_add(entry->roms_raw, g_bytes_ref(rel_raw));
        note_rom_format(entry, basename);
        if (result->ambiguous)
            entry->ambiguous = TRUE;
        break;
    case RH_CLASSIFY_ARCHIVE:
        /* 压缩包整体作为一个 ROM；平台由内容决定，预扫描阶段不展开 */
        g_ptr_array_add(entry->roms, g_strdup(rel_path));
        g_ptr_array_add(entry->roms_raw, g_bytes_ref(rel_raw));
        note_rom_format(entry, basename);
        break;
    case RH_CLASSIFY_PATCH:
        g_ptr_array_add(entry->patches, g_strdup(rel_path));
        g_ptr_array_add(entry->patches_raw, g_bytes_ref(rel_raw));
        break;
    case RH_CLASSIFY_MEDIA: {
        RhImportMediaFile *media = g_new0(RhImportMediaFile, 1);
        media->kind = g_strdup(result->media_kind);
        media->filename = g_strdup(rel_path);
        media->filename_raw = g_bytes_ref(rel_raw);
        g_ptr_array_add(entry->media, media);
        break;
    }
    case RH_CLASSIFY_UNKNOWN:
    default:
        plan->skipped_unknown++;
        consumed = FALSE;
        break;
    }

    rh_classify_result_free(result);
    return consumed;
}

static gchar *relative_join(const char *prefix, const char *name)
{
    return (prefix == NULL || prefix[0] == '\0')
               ? g_strdup(name)
               : g_strconcat(prefix, "/", name, NULL);
}

/* 用原始字节定位磁盘上的真实文件；Windows 上转义名不可定位，返回 NULL。 */
static gchar *child_native_path(const char *dir, const RhFName *name)
{
    gchar *native = rh_fname_native_name(name);
    if (native == NULL)
        return NULL;
    gchar *full = g_build_filename(dir, native, NULL);
    g_free(native);
    return full;
}

/* 扫描游戏目录：本层文件与媒体子目录归当前条目；其余子目录递归为独立条目，
 * 这样 "目录/子目录/ROM" 的层级也能被发现，而不是把顶层目录当成空条目。 */
static void resolve_platform(RhImportPlanEntry *entry,
                             const RhPlatformRules *rules,
                             const char *root_hint);
static void fill_game_dir(RhImportPlanEntry *entry, const char *root);
static gint cmp_fnames(gconstpointer a, gconstpointer b);
static void scan_game_tree(RhImportPlan *plan, const RhPlatformRules *rules,
                           const char *root, RhFName *subdir,
                           const char *entry_name, guint depth,
                           const char *platform_hint);
static void scan_platform_container(RhImportPlan *plan,
                                    const RhPlatformRules *rules,
                                    const char *root, RhFName *subdir,
                                    const char *platform_id, guint depth);
static void plan_add_file(RhImportPlan *plan, const RhPlatformRules *rules,
                          const char *source_dir, RhFName *item,
                          const char *full, const char *platform_hint);
static gboolean dir_is_platform_container(const RhPlatformRules *rules,
                                          const char *path);
static gchar *clean_game_name(const RhPlatformRules *rules, const char *display);
/* 把新加入条目的 ROM 路径补上目录前缀（相对计划根），原始字节同步拼接。 */
static void prefix_new_entries(RhImportPlan *plan, guint before,
                               const RhFName *subdir)
{
    for (guint e = before; e < plan->entries->len; e++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, e);
        if (entry->is_patch_bundle || entry->roms->len == 0)
            continue;
        const gchar *base = g_ptr_array_index(entry->roms, 0);
        gchar *prefixed = g_strconcat(subdir->display, "/", base, NULL);
        g_free(g_ptr_array_index(entry->roms, 0));
        entry->roms->pdata[0] = prefixed;
        if (entry->roms_raw->len > 0) {
            GBytes *joined_raw = rh_fname_join_raw(
                subdir->raw, g_ptr_array_index(entry->roms_raw, 0));
            g_bytes_unref(g_ptr_array_index(entry->roms_raw, 0));
            entry->roms_raw->pdata[0] = joined_raw;
        }
    }
}

static void scan_game_tree(RhImportPlan *plan, const RhPlatformRules *rules,
                           const char *root, RhFName *subdir,
                           const char *entry_name, guint depth,
                           const char *platform_hint)
{
    /* 目录名作游戏名时也剥掉尾部可识别后缀（如 "Sonic.md/" → "Sonic"），
     * 但保留原串给后面的平台名判断用。 */
    gchar *clean_name = clean_game_name(rules, entry_name);
    RhImportPlanEntry *entry = entry_new(subdir->display, subdir->raw,
                                         clean_name != NULL ? clean_name
                                                            : entry_name);
    g_free(clean_name);
    gchar *dir_path = child_native_path(root, subdir);
    GDir *dir = dir_path != NULL ? g_dir_open(dir_path, 0, NULL) : NULL;
    if (dir == NULL) {
        g_free(dir_path);
        rh_import_entry_free(entry);
        return;
    }

    /* 先收集排序，保证递归顺序稳定；按原始字节排序。 */
    GPtrArray *children = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_fname_free);
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        RhFName *child = rh_fname_from_bytes(name, -1);
        if (fname_is_hidden(child)) {
            rh_fname_free(child);
            continue;
        }
        if (child != NULL)
            g_ptr_array_add(children, child);
    }
    g_dir_close(dir);
    g_ptr_array_sort(children, cmp_fnames);

    /* 目录里没有补丁、也没有媒体子目录时，按“一个文件一条游戏”处理：
     * 装着多个游戏的目录不会被粘成一条，单个游戏目录也不受影响。 */
    gboolean split_files = TRUE;
    for (guint c = 0; c < children->len; c++) {
        RhFName *child = g_ptr_array_index(children, c);
        gchar *full = child_native_path(dir_path, child);
        if (full == NULL)
            continue;
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            if (media_dir_kind(rules, child->display) != NULL)
                split_files = FALSE;
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            RhClassifyResult *result = rh_classify_file(rules, child->display);
            if (result->kind == RH_CLASSIFY_PATCH)
                split_files = FALSE;
            rh_classify_result_free(result);
        }
        g_free(full);
        if (!split_files)
            break;
    }

    if (split_files) {
        rh_import_entry_free(entry);
        /* 本目录名若就是平台名，作拆条后的平台提示 */
        RhPlatform *self_platform = rh_platform_by_id(rules, entry_name);
        const char *file_hint =
            self_platform != NULL ? self_platform->id : platform_hint;
        for (guint c = 0; c < children->len; c++) {
            RhFName *child = g_ptr_array_index(children, c);
            account_name(plan, child);

            gchar *full = child_native_path(dir_path, child);
            if (full == NULL)
                continue;

            if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
                if (depth < 8) {
                    gchar *display = g_strconcat(subdir->display, "/",
                                                 child->display, NULL);
                    RhFName joined = {
                        .display = display,
                        .raw = rh_fname_join_raw(subdir->raw, child->raw),
                        .encoding = child->encoding,
                    };
                    RhPlatform *by_child =
                        rh_platform_by_id(rules, child->display);
                    if (by_child != NULL
                        && dir_is_platform_container(rules, full)) {
                        scan_platform_container(plan, rules, root, &joined,
                                                by_child->id, depth + 1);
                    } else {
                        scan_game_tree(plan, rules, root, &joined,
                                       child->display, depth + 1, file_hint);
                    }
                    g_free(display);
                    g_bytes_unref(joined.raw);
                }
            } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
                const guint before = plan->entries->len;
                plan_add_file(plan, rules, root, child, full, file_hint);
                prefix_new_entries(plan, before, subdir);
            }
            g_free(full);
        }
        g_ptr_array_unref(children);
        g_free(dir_path);
        return;
    }

    for (guint c = 0; c < children->len; c++) {
        RhFName *child = g_ptr_array_index(children, c);
        account_name(plan, child);

        gchar *full = child_native_path(dir_path, child);
        if (full == NULL)
            continue;

        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            const gchar *kind = media_dir_kind(rules, child->display);
            if (kind != NULL) {
                GDir *media_dir = g_dir_open(full, 0, NULL);
                if (media_dir != NULL) {
                    const gchar *media_name;
                    while ((media_name = g_dir_read_name(media_dir)) != NULL) {
                        RhFName *media_fname = rh_fname_from_bytes(media_name, -1);
                        if (media_fname == NULL)
                            continue;
                        if (fname_is_hidden(media_fname)) {
                            rh_fname_free(media_fname);
                            continue;
                        }
                        account_name(plan, media_fname);

                        gchar *media_full = child_native_path(full, media_fname);
                        if (media_full != NULL
                            && g_file_test(media_full, G_FILE_TEST_IS_REGULAR)) {
                            RhImportMediaFile *media = g_new0(RhImportMediaFile, 1);
                            media->kind = g_strdup(kind);
                            media->filename =
                                relative_join(child->display, media_fname->display);
                            media->filename_raw =
                                rh_fname_join_raw(child->raw, media_fname->raw);
                            g_ptr_array_add(entry->media, media);
                            plan->files_scanned++;
                        }
                        g_free(media_full);
                        rh_fname_free(media_fname);
                    }
                    g_dir_close(media_dir);
                }
            } else if (depth < 8) {
                gchar *display = g_strconcat(subdir->display, "/",
                                             child->display, NULL);
                RhFName joined = {
                    .display = display,
                    .raw = rh_fname_join_raw(subdir->raw, child->raw),
                    .encoding = child->encoding,
                };
                /* 子目录名是平台且确实装着多个游戏时当容器递归；
                 * 否则本目录整体是一个游戏 */
                RhPlatform *by_child = rh_platform_by_id(rules, child->display);
                if (by_child != NULL && dir_is_platform_container(rules, full)) {
                    scan_platform_container(plan, rules, root, &joined,
                                            by_child->id, depth + 1);
                } else {
                    scan_game_tree(plan, rules, root, &joined, child->display,
                                   depth + 1, platform_hint);
                }
                g_free(display);
                g_bytes_unref(joined.raw);
            }
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            plan->files_scanned++;
            consume_file(plan, entry, rules, child->display, child->raw,
                         child->display);
        }
        g_free(full);
    }
    g_ptr_array_unref(children);
    g_free(dir_path);

    if (entry->roms->len > 0 || entry->patches->len > 0) {
        resolve_platform(entry, rules, platform_hint);
        fill_game_dir(entry, root);
        g_ptr_array_add(plan->entries, entry);
    } else {
        rh_import_entry_free(entry);
    }
}

/* 平台名目录什么时候当“容器”（里面每个文件各成一条游戏）？
 * 只有它确实装着多个游戏文件、且顶层没有补丁或媒体目录时才这么看；
 * 否则仍按“整个目录是一个游戏”处理，避免把单游戏的散包拆散。 */
static gboolean dir_is_platform_container(const RhPlatformRules *rules,
                                          const char *path)
{
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir == NULL)
        return FALSE;

    guint games = 0;
    gboolean has_patch = FALSE;
    gboolean has_media_dir = FALSE;
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        if (name[0] == '.')
            continue;
        gchar *full = g_build_filename(path, name, NULL);
        gboolean is_dir = g_file_test(full, G_FILE_TEST_IS_DIR);
        if (is_dir) {
            if (media_dir_kind(rules, name) != NULL)
                has_media_dir = TRUE;
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            RhClassifyResult *result = rh_classify_file(rules, name);
            if (result->kind == RH_CLASSIFY_PATCH)
                has_patch = TRUE;
            else if (result->kind == RH_CLASSIFY_ROM
                     || result->kind == RH_CLASSIFY_ARCHIVE)
                games++;
            rh_classify_result_free(result);
        }
        g_free(full);
    }
    g_dir_close(dir);
    return !has_patch && !has_media_dir && games >= 2;
}
static void scan_platform_container(RhImportPlan *plan,
                                    const RhPlatformRules *rules,
                                    const char *root, RhFName *subdir,
                                    const char *platform_id, guint depth)
{
    gchar *dir_path = child_native_path(root, subdir);
    GDir *dir = dir_path != NULL ? g_dir_open(dir_path, 0, NULL) : NULL;
    if (dir == NULL) {
        g_free(dir_path);
        return;
    }

    GPtrArray *children = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_fname_free);
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        RhFName *child = rh_fname_from_bytes(name, -1);
        if (fname_is_hidden(child)) {
            rh_fname_free(child);
            continue;
        }
        if (child != NULL)
            g_ptr_array_add(children, child);
    }
    g_dir_close(dir);
    g_ptr_array_sort(children, cmp_fnames);

    for (guint c = 0; c < children->len; c++) {
        RhFName *child = g_ptr_array_index(children, c);
        account_name(plan, child);

        gchar *full = child_native_path(dir_path, child);
        if (full == NULL)
            continue;

        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            if (depth < 8) {
                gchar *display = g_strconcat(subdir->display, "/",
                                             child->display, NULL);
                RhFName joined = {
                    .display = display,
                    .raw = rh_fname_join_raw(subdir->raw, child->raw),
                    .encoding = child->encoding,
                };
                RhPlatform *by_child = rh_platform_by_id(rules, child->display);
                if (by_child != NULL && dir_is_platform_container(rules, full)) {
                    scan_platform_container(plan, rules, root, &joined,
                                            by_child->id, depth + 1);
                } else {
                    scan_game_tree(plan, rules, root, &joined, child->display,
                                   depth + 1, platform_id);
                }
                g_free(display);
                g_bytes_unref(joined.raw);
            }
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            /* 容器里的文件路径要带上平台目录前缀（相对计划根） */
            const guint before = plan->entries->len;
            plan_add_file(plan, rules, root, child, full, platform_id);
            for (guint e = before; e < plan->entries->len; e++) {
                RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, e);
                if (entry->is_patch_bundle || entry->roms->len == 0)
                    continue;
                const gchar *base = g_ptr_array_index(entry->roms, 0);
                gchar *prefixed =
                    g_strconcat(subdir->display, "/", base, NULL);
                g_free(g_ptr_array_index(entry->roms, 0));
                entry->roms->pdata[0] = prefixed;
                if (entry->roms_raw->len > 0) {
                    GBytes *joined_raw = rh_fname_join_raw(
                        subdir->raw, g_ptr_array_index(entry->roms_raw, 0));
                    g_bytes_unref(g_ptr_array_index(entry->roms_raw, 0));
                    entry->roms_raw->pdata[0] = joined_raw;
                }
            }
        }
        g_free(full);
    }
    g_ptr_array_unref(children);
    g_free(dir_path);
}

/* 目录名给定了平台时，再用扩展名复核：目录里混进别的平台文件时不能静默归错。 */
static gboolean roms_fit_platform(const RhImportPlanEntry *entry,
                                  const RhPlatformRules *rules,
                                  const char *platform_id)
{
    if (entry->roms->len == 0)
        return TRUE;

    for (guint i = 0; i < entry->roms->len; i++) {
        const gchar *file = g_ptr_array_index(entry->roms, i);
        GPtrArray *candidates = rh_platform_candidates_for_file(rules, file);
        if (candidates->len == 0) {
            /* 未知扩展名（含压缩包）：无法复核，仍以目录名为准 */
            g_ptr_array_free(candidates, TRUE);
            continue;
        }
        gboolean fit = FALSE;
        for (guint c = 0; c < candidates->len; c++) {
            const RhPlatform *p = g_ptr_array_index(candidates, c);
            if (g_strcmp0(p->id, platform_id) == 0) {
                fit = TRUE;
                break;
            }
        }
        g_ptr_array_free(candidates, TRUE);
        if (!fit)
            return FALSE;
    }
    return TRUE;
}

/* 平台：目录名优先，其次来源根目录名，最后看 ROM 候选是否唯一 */
static void resolve_platform(RhImportPlanEntry *entry, const RhPlatformRules *rules,
                             const char *root_hint)
{
    RhPlatform *by_dir = rh_platform_by_id(rules, entry->source_subdir);
    if (by_dir != NULL) {
        if (roms_fit_platform(entry, rules, by_dir->id)) {
            entry->platform = g_strdup(by_dir->id);
        } else {
            /* 目录名与文件扩展名不符（如 psp/ 里放了 .nes），交给用户指定 */
            entry->ambiguous = TRUE;
        }
        return;
    }

    /* 直接拖入的目录本身就叫 psp/nes 之类时，顶层文件按目录名定平台，
     * 同样用扩展名复核。 */
    if (root_hint != NULL) {
        if (roms_fit_platform(entry, rules, root_hint)) {
            entry->platform = g_strdup(root_hint);
        } else {
            entry->ambiguous = TRUE;
        }
        return;
    }

    gchar *decided = NULL;
    for (guint i = 0; i < entry->roms->len; i++) {
        const gchar *file = g_ptr_array_index(entry->roms, i);
        GPtrArray *candidates = rh_platform_candidates_for_file(rules, file);
        if (candidates->len == 1) {
            const gchar *id = ((RhPlatform *)g_ptr_array_index(candidates, 0))->id;
            if (decided == NULL)
                decided = g_strdup(id);
            else if (g_strcmp0(decided, id) != 0) {
                g_free(decided);
                decided = NULL;
                g_ptr_array_free(candidates, TRUE);
                break;
            }
        } else if (candidates->len > 1) {
            g_free(decided);
            decided = NULL;
            g_ptr_array_free(candidates, TRUE);
            break;
        }
        g_ptr_array_free(candidates, TRUE);
    }

    entry->platform = decided;
    if (decided == NULL)
        entry->ambiguous = TRUE;
}

static void fill_game_dir(RhImportPlanEntry *entry, const char *root)
{
    if (entry->platform == NULL)
        return;

    gchar *safe_name = rh_str_sanitize_component(entry->name);
    entry->game_dir = g_strconcat(entry->platform, "/", safe_name, NULL);
    g_free(safe_name);

    gchar *target = g_build_filename(root, entry->game_dir, NULL);
    entry->target_exists = g_file_test(target, G_FILE_TEST_IS_DIR);
    g_free(target);
}

static gint cmp_fnames(gconstpointer a, gconstpointer b)
{
    const RhFName *fa = *(const RhFName *const *)a;
    const RhFName *fb = *(const RhFName *const *)b;
    return g_bytes_compare(fa->raw, fb->raw);
}

/* rom_format 只接受 DDL 里的取值；.rar 等无语义容器按 raw 记。 */
static gchar *container_format_for(const gchar *filename)
{
    gchar *ext = rh_str_extension(filename);
    gchar *format = NULL;
    if (ext != NULL && g_strcmp0(ext, ".zip") == 0)
        format = g_strdup("zip");
    else if (ext != NULL && g_strcmp0(ext, ".7z") == 0)
        format = g_strdup("7z");
    else if (ext != NULL && g_strcmp0(ext, ".chd") == 0)
        format = g_strdup("chd");
    else if (ext != NULL && g_strcmp0(ext, ".cso") == 0)
        format = g_strdup("cso");
    else if (ext != NULL && g_strcmp0(ext, ".wbfs") == 0)
        format = g_strdup("wbfs");
    else if (ext != NULL && g_strcmp0(ext, ".iso") == 0)
        format = g_strdup("iso");
    else if (ext != NULL && g_strcmp0(ext, ".pkg") == 0)
        format = g_strdup("pkg");
    g_free(ext);
    return format != NULL ? format : g_strdup("raw");
}

/* 从显示名末尾逐层剥掉所有可识别后缀：归档后缀（.zip/.7z/...）、各平台
 * ROM 后缀、补丁后缀（.ips/.bps/...）、媒体后缀（.png/.mp4/...），以及
 * p8.png 这类复合后缀。只剥尾部、逐段判断，遇到不可识别的段就停，所以
 * "Mr. Do" / "Foo v1.2" 里的点不会被误剥。
 *
 * 补丁/媒体后缀也要剥：hack.ips → hack、cover.png → cover，与原先
 * rh_str_stem 只剥末段的行为保持一致。
 *
 * 例：Sonic.md.zip → Sonic.md → Sonic；celeste.p8.png → celeste.p8 → celeste。 */
static gchar *clean_game_name(const RhPlatformRules *rules, const char *display)
{
    gchar *name = g_strdup(display != NULL ? display : "");
    for (;;) {
        RhClassifyResult *result = rh_classify_file(rules, name);
        /* 任何非 UNKNOWN 的分类都说明当前末段是一个可识别后缀，剥掉它。 */
        gboolean recognized = (result->kind != RH_CLASSIFY_UNKNOWN);
        rh_classify_result_free(result);
        if (!recognized)
            break;
        gchar *next = rh_str_stem(name);
        if (next == NULL || g_strcmp0(next, name) == 0) {
            g_free(next);
            break;
        }
        g_free(name);
        name = next;
    }
    return name;
}

static void add_single_entry(RhImportPlan *plan, const RhPlatformRules *rules,
                             const char *source_dir, RhFName *item,
                             gboolean ambiguous, gboolean is_arcade,
                             const gchar *rom_format,
                             const gchar *fallback_platform,
                             const char *platform_hint)
{
    /* 单文件条目用剥掉全部可识别后缀的主名作游戏名，避免生成
     * "Sonic.md/" 这种内层后缀残留的目录。 */
    gchar *stem = clean_game_name(rules, item->display);
    RhImportPlanEntry *entry = entry_new("", NULL,
                                         stem != NULL ? stem : item->display);
    g_free(stem);
    g_ptr_array_add(entry->roms, g_strdup(item->display));
    g_ptr_array_add(entry->roms_raw, g_bytes_ref(item->raw));
    entry->ambiguous = ambiguous;
    entry->is_arcade = is_arcade;
    if (rom_format != NULL) {
        g_free(entry->rom_format);
        entry->rom_format = g_strdup(rom_format);
    }
    resolve_platform(entry, rules,
                     platform_hint != NULL ? platform_hint : plan->root_platform);
    if (entry->platform == NULL && fallback_platform != NULL) {
        /* 压缩包内容已给出平台，就不用再问用户 */
        entry->platform = g_strdup(fallback_platform);
        entry->ambiguous = FALSE;
    }
    fill_game_dir(entry, source_dir);
    g_ptr_array_add(plan->entries, entry);
}

/* 压缩包内容给出的平台候选记到条目上：GUI 的「指定平台」框按它列选项，
 * 而不是按外层 .zip 后缀退化成“全部平台”。 */
static void set_entry_platform_candidates(RhImportPlanEntry *entry,
                                          const GPtrArray *candidates)
{
    if (entry == NULL || candidates == NULL || candidates->len == 0)
        return;
    if (entry->platform_candidates == NULL)
        entry->platform_candidates = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < candidates->len; i++)
        g_ptr_array_add(entry->platform_candidates,
                        g_strdup(g_ptr_array_index(candidates, i)));
}

static void add_patch_bundle_entry(RhImportPlan *plan,
                                   const RhPlatformRules *rules,
                                   RhFName *item,
                                   const RhArchiveList *list,
                                   const gchar *rom_format)
{
    /* 补丁包不建游戏目录，名字保留原始文件名（含后缀）方便用户辨认。 */
    RhImportPlanEntry *entry = entry_new("", NULL, item->display);
    entry->is_patch_bundle = TRUE;
    g_ptr_array_add(entry->roms, g_strdup(item->display));
    g_ptr_array_add(entry->roms_raw, g_bytes_ref(item->raw));
    if (rom_format != NULL) {
        g_free(entry->rom_format);
        entry->rom_format = g_strdup(rom_format);
    }

    for (guint i = 0; i < list->entries->len; i++) {
        RhArchiveEntry *archived = g_ptr_array_index(list->entries, i);
        if (archived->is_dir)
            continue;
        RhClassifyResult *result = rh_classify_file(rules, archived->pathname);
        if (result->kind == RH_CLASSIFY_PATCH) {
            g_ptr_array_add(entry->patches, g_strdup(archived->pathname));
            g_ptr_array_add(entry->patches_raw,
                            g_bytes_ref(archived->raw_pathname));
        }
        rh_classify_result_free(result);
    }
    g_ptr_array_add(plan->entries, entry);
}

/* 按扩展名/压缩包内容把单个文件加入计划。 */
static void plan_add_file(RhImportPlan *plan, const RhPlatformRules *rules,
                          const char *source_dir, RhFName *item,
                          const char *full, const char *platform_hint)
{
    plan->files_scanned++;
    RhClassifyResult *result = rh_classify_file(rules, item->display);
    if (result->kind == RH_CLASSIFY_MEDIA) {
        /* 顶层单独出现的媒体：可能属于某个游戏，交给用户判定（R9）。 */
        gchar *format = container_format_for(item->display);
        add_single_entry(plan, rules, source_dir, item, FALSE, FALSE, format,
                         NULL, platform_hint);
        g_free(format);
        mark_attach_decision(plan,
                             g_ptr_array_index(plan->entries,
                                               plan->entries->len - 1),
                             result->media_kind);
    } else if (result->kind == RH_CLASSIFY_UNKNOWN) {
        plan->skipped_unknown++;
    } else if (result->kind == RH_CLASSIFY_ARCHIVE) {
        RhArchiveList *list = NULL;
        RhErr list_err = rh_archive_list(full, &list);
        if (list_err != RH_OK) {
            /* 列不出索引（损坏/不支持的容器）：按普通文件保留，不丢数据 */
            add_single_entry(plan, rules, source_dir, item, FALSE, FALSE,
                             container_format_for(item->display), NULL,
                             platform_hint);
        } else {
            GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
            for (guint k = 0; k < list->entries->len; k++) {
                RhArchiveEntry *e = g_ptr_array_index(list->entries, k);
                if (!e->is_dir)
                    g_ptr_array_add(paths, g_strdup(e->pathname));
            }
            RhArchiveClassifyResult *ac = rh_classify_archive(rules, paths);
            gchar *format = container_format_for(item->display);
            if (ac->branch == RH_ARCHIVE_PATCHES) {
                plan->skipped_patch_archives++;
                add_patch_bundle_entry(plan, rules, item, list, format);
            } else if (ac->branch == RH_ARCHIVE_MIXED) {
                plan->skipped_mixed_archives++;
                add_single_entry(plan, rules, source_dir, item,
                                 TRUE, FALSE, format, NULL, platform_hint);
                set_entry_platform_candidates(
                    g_ptr_array_index(plan->entries, plan->entries->len - 1),
                    ac->candidates);
            } else if (ac->branch == RH_ARCHIVE_AMBIGUOUS) {
                plan->skipped_ambiguous_archives++;
                add_single_entry(plan, rules, source_dir, item,
                                 TRUE, FALSE, format, NULL, platform_hint);
                set_entry_platform_candidates(
                    g_ptr_array_index(plan->entries, plan->entries->len - 1),
                    ac->candidates);
            } else {
                add_single_entry(plan, rules, source_dir, item, FALSE,
                                 ac->branch == RH_ARCHIVE_ARCADE,
                                 format, ac->platform, platform_hint);
                /* 街机包内的成员后缀（.bin/.rom）会命中一大堆平台，那不代表
                 * 这包属于它们；街机 ZIP 的平台候选仍按外层 .zip 的后缀给。 */
                if (ac->branch == RH_ARCHIVE_PSV) {
                    set_entry_platform_candidates(
                        g_ptr_array_index(plan->entries, plan->entries->len - 1),
                        ac->candidates);
                }
            }
            g_free(format);
            rh_archive_classify_free(ac);
            g_ptr_array_free(paths, TRUE);
            rh_archive_list_free(list);
        }
    } else {
        gchar *format = container_format_for(item->display);
        add_single_entry(plan, rules, source_dir, item, result->ambiguous,
                         FALSE, format, NULL, platform_hint);
        g_free(format);
        /* 补丁后缀（.ips/.pkg/.cia 等）单独出现时先问用户是本体还是补丁 */
        if (result->kind == RH_CLASSIFY_PATCH
            || (result->kind == RH_CLASSIFY_ROM
                && ext_is_patch_like(rules, item->display))) {
            mark_attach_decision(plan,
                                 g_ptr_array_index(plan->entries,
                                                   plan->entries->len - 1),
                                 NULL);
        }
    }
    rh_classify_result_free(result);
}

/* 多碟：同一目录里仅碟号不同的文件应合成一个条目，才能生成按碟号排序的 m3u。
 * 返回去掉碟号标记后的名字（保留原始大小写）；不是碟片文件返回 NULL。 */
static gchar *disc_base_name(const gchar *filename)
{
    int disc = 0;
    if (filename == NULL || !rh_str_parse_disc(filename, &disc))
        return NULL;

    /* 只在文件名（不含目录）上找碟号，避免把平台目录名并进游戏名 */
    const gchar *base_name = rh_str_basename(filename);
    gchar *stem = rh_str_stem(base_name != NULL ? base_name : filename);
    if (stem == NULL)
        return NULL;

    static const char *const keywords[] = { "disc", "disk", "cd", "side" };
    gchar *lower = g_ascii_strdown(stem, -1);
    gsize cut = strlen(lower);
    for (gsize k = 0; k < G_N_ELEMENTS(keywords); k++) {
        const gchar *p = lower;
        while ((p = strstr(p, keywords[k])) != NULL) {
            const gsize off = (gsize)(p - lower);
            const gboolean boundary =
                off == 0 || !g_ascii_isalpha(lower[off - 1]);
            if (boundary) {
                if (off < cut)
                    cut = off;
                break;
            }
            p += strlen(keywords[k]);
        }
    }
    if (cut == strlen(lower)) {
        g_free(lower);
        g_free(stem);
        return NULL;
    }
    while (cut > 0 && (lower[cut - 1] == ' ' || lower[cut - 1] == '-'
                       || lower[cut - 1] == '_' || lower[cut - 1] == '.'
                       || lower[cut - 1] == '(' || lower[cut - 1] == '['))
        cut--;

    gchar *name = g_strndup(stem, cut);
    g_free(lower);
    g_free(stem);
    return name;
}

/* 把同目录、同名前缀、碟号不同的单文件条目合并成一条多碟游戏。 */
static void merge_disc_entries(RhImportPlan *plan, const RhPlatformRules *rules)
{
    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *a = g_ptr_array_index(plan->entries, i);
        if (a->is_patch_bundle || a->needs_attach_decision || a->roms->len != 1)
            continue;
        gchar *base = disc_base_name(g_ptr_array_index(a->roms, 0));
        if (base == NULL)
            continue;

        for (guint j = i + 1; j < plan->entries->len;) {
            RhImportPlanEntry *b = g_ptr_array_index(plan->entries, j);
            gboolean merged = FALSE;
            if (!b->is_patch_bundle && !b->needs_attach_decision
                && b->roms->len == 1
                && g_strcmp0(b->platform, a->platform) == 0) {
                gchar *other = disc_base_name(g_ptr_array_index(b->roms, 0));
                if (other != NULL && g_strcmp0(base, other) == 0) {
                    g_ptr_array_add(a->roms,
                                    g_strdup(g_ptr_array_index(b->roms, 0)));
                    g_ptr_array_add(a->roms_raw,
                                    g_bytes_ref(g_ptr_array_index(b->roms_raw, 0)));
                    while (b->media->len > 0)
                        g_ptr_array_add(a->media,
                                        g_ptr_array_steal_index(b->media, 0));
                    while (b->patches->len > 0) {
                        g_ptr_array_add(a->patches,
                                        g_ptr_array_steal_index(b->patches, 0));
                        g_ptr_array_add(a->patches_raw,
                                        g_ptr_array_steal_index(b->patches_raw, 0));
                    }
                    g_free(a->name);
                    a->name = clean_game_name(rules, base);
                    fill_game_dir(a, plan->source_dir);
                    g_ptr_array_remove_index(plan->entries, j);
                    merged = TRUE;
                }
                g_free(other);
            }
            if (!merged)
                j++;
        }
        g_free(base);
    }
}

RhImportPlan *rh_import_plan_scan(const RhPlatformRules *rules, const char *source_dir,
                                  RhErr *out_err)
{
    RhImportPlan *plan = g_new0(RhImportPlan, 1);
    plan->entries = g_ptr_array_new_with_free_func((GDestroyNotify)rh_import_entry_free);
    plan->source_dir = g_strdup(source_dir);

    if (out_err != NULL)
        *out_err = RH_OK;
    if (rules == NULL || source_dir == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return plan;
    }

    GDir *dir = g_dir_open(source_dir, 0, NULL);
    if (dir == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_IO;
        return plan;
    }

    /* 直接拖入的目录本身叫 psp/nes 之类时，把它作为顶层文件的平台提示 */
    gchar *root_base = g_path_get_basename(source_dir);
    RhPlatform *root_platform = rh_platform_by_id(rules, root_base);
    if (root_platform != NULL)
        plan->root_platform = g_strdup(root_platform->id);
    g_free(root_base);

    /* 先收集并排序，保证计划稳定可复现；按原始字节排序，不受解码影响 */
    GPtrArray *names = g_ptr_array_new_with_free_func((GDestroyNotify)rh_fname_free);
    const gchar *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        RhFName *fname = rh_fname_from_bytes(name, -1);
        if (fname_is_hidden(fname)) {
            rh_fname_free(fname);
            continue;
        }
        if (fname != NULL)
            g_ptr_array_add(names, fname);
    }
    g_dir_close(dir);
    g_ptr_array_sort(names, cmp_fnames);

    for (guint i = 0; i < names->len; i++) {
        RhFName *item = g_ptr_array_index(names, i);
        account_name(plan, item);

        gchar *full = child_native_path(source_dir, item);
        if (full == NULL)
            continue;

        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            RhPlatform *by_child = rh_platform_by_id(rules, item->display);
            if (by_child != NULL && dir_is_platform_container(rules, full)) {
                scan_platform_container(plan, rules, source_dir, item,
                                        by_child->id, 1);
            } else {
                scan_game_tree(plan, rules, source_dir, item, item->display, 0,
                               plan->root_platform);
            }
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            plan_add_file(plan, rules, source_dir, item, full,
                          plan->root_platform);
        }

        g_free(full);
    }

    g_ptr_array_free(names, TRUE);
    merge_disc_entries(plan, rules);
    return plan;
}

/* 只扫描用户选中的若干文件；source_dir 为这些文件所在的同一目录。 */
RhImportPlan *rh_import_plan_scan_files(const RhPlatformRules *rules,
                                        const char *source_dir,
                                        const char *const *filenames,
                                        guint count, RhErr *out_err)
{
    RhImportPlan *plan = g_new0(RhImportPlan, 1);
    plan->entries = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_import_entry_free);
    plan->source_dir = g_strdup(source_dir);

    if (out_err != NULL)
        *out_err = RH_OK;
    if (rules == NULL || source_dir == NULL || filenames == NULL || count == 0) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return plan;
    }

    gchar *root_base = g_path_get_basename(source_dir);
    RhPlatform *root_platform = rh_platform_by_id(rules, root_base);
    if (root_platform != NULL)
        plan->root_platform = g_strdup(root_platform->id);
    g_free(root_base);

    for (guint i = 0; i < count; i++) {
        if (filenames[i] == NULL || filenames[i][0] == '\0')
            continue;
        RhFName *item = rh_fname_from_utf8(filenames[i]);
        if (item == NULL)
            continue;
        account_name(plan, item);

        gchar *full = g_build_filename(source_dir, item->display, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            plan_add_file(plan, rules, source_dir, item, full,
                          plan->root_platform);
        } else {
            plan->skipped_unknown++;
        }
        g_free(full);
        rh_fname_free(item);
    }
    merge_disc_entries(plan, rules);
    return plan;
}

void rh_import_plan_set_root(RhImportPlan *plan, const char *root)
{
    if (plan == NULL || root == NULL)
        return;

    for (guint i = 0; i < plan->entries->len; i++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, i);
        if (entry->game_dir == NULL) {
            entry->target_exists = FALSE;
            continue;
        }
        gchar *target = g_build_filename(root, entry->game_dir, NULL);
        entry->target_exists = g_file_test(target, G_FILE_TEST_IS_DIR);
        g_free(target);
    }
}

gboolean rh_import_entry_assign_platform(RhImportPlanEntry *entry,
                                         const char *platform,
                                         const char *root)
{
    if (entry == NULL || platform == NULL || platform[0] == '\0' || root == NULL)
        return FALSE;

    g_free(entry->platform);
    entry->platform = g_strdup(platform);
    entry->ambiguous = FALSE;

    g_free(entry->game_dir);
    entry->game_dir = NULL;
    entry->target_exists = FALSE;
    fill_game_dir(entry, root);
    return TRUE;
}

gboolean rh_import_entry_assign_patch_target(RhImportPlanEntry *entry,
                                             RhStore *store,
                                             const char *game_id)
{
    if (entry == NULL || !entry->is_patch_bundle || store == NULL ||
        game_id == NULL || game_id[0] == '\0')
        return FALSE;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (game == NULL || err != RH_OK) {
        rh_game_free(game);
        return FALSE;
    }

    g_free(entry->target_game_id);
    entry->target_game_id = g_strdup(game->id);
    g_free(entry->platform);
    entry->platform = g_strdup(game->platform);
    g_free(entry->game_dir);
    entry->game_dir = g_strdup(game->dir_path);
    entry->target_exists = FALSE;
    entry->ambiguous = FALSE;
    rh_game_free(game);
    return TRUE;
}

void rh_import_entry_set_game(RhImportPlanEntry *entry)
{
    if (entry == NULL)
        return;
    entry->needs_attach_decision = FALSE;
    entry->attach_kind = RH_ATTACH_NONE;
    g_clear_pointer(&entry->attach_media_kind, g_free);
    g_clear_pointer(&entry->attach_target, g_free);
}

gboolean rh_import_entry_set_attachment(RhImportPlanEntry *entry,
                                        const RhPlatformRules *rules,
                                        RhAttachKind kind,
                                        const char *media_kind)
{
    if (entry == NULL || rules == NULL || entry->roms->len != 1)
        return FALSE;
    if (kind != RH_ATTACH_PATCH && kind != RH_ATTACH_MEDIA)
        return FALSE;
    if (kind == RH_ATTACH_MEDIA && !rh_media_kind_valid(media_kind))
        return FALSE;

    const gchar *base =
        rh_str_basename(g_ptr_array_index(entry->roms, 0));
    if (base == NULL)
        return FALSE;

    gchar *target = NULL;
    if (kind == RH_ATTACH_PATCH) {
        target = g_strconcat("patcher/", base, NULL);
    } else {
        const gchar *dir = rh_platform_media_dir(rules, media_kind);
        target = g_strconcat(dir != NULL ? dir : media_kind, "/", base, NULL);
    }

    g_free(entry->attach_target);
    entry->attach_target = target;
    entry->attach_kind = kind;
    g_free(entry->attach_media_kind);
    entry->attach_media_kind =
        kind == RH_ATTACH_MEDIA ? g_strdup(media_kind) : NULL;
    entry->needs_attach_decision = FALSE;
    entry->ambiguous = FALSE;
    g_clear_pointer(&entry->platform, g_free);
    g_clear_pointer(&entry->game_dir, g_free);
    g_clear_pointer(&entry->target_game_id, g_free);
    entry->target_exists = FALSE;
    return TRUE;
}

/* 媒体在库内的名字必须与主 ROM 同名（前端按 ROM 文件名找媒体），而 ROM
 * 文件名和游戏名常常不同，所以基准取主 ROM 主干：多碟用去碟号主名（与导出
 * 的 m3u 对齐），其次第一条 ROM，空 ROM 条目才退回游戏名。 */
gchar *rh_import_media_stem(RhStore *store, const RhGame *game)
{
    if (game == NULL)
        return g_strdup("media");
    if (game->is_multi_disc && game->game_main_name != NULL &&
        game->game_main_name[0] != '\0') {
        gchar *stem = rh_str_sanitize_component(game->game_main_name);
        if (stem != NULL && stem[0] != '\0')
            return stem;
        g_free(stem);
    }

    RhErr err = RH_OK;
    GPtrArray *roms = store_roms_for_game(store, game->id, &err);
    gchar *stem = NULL;
    if (roms != NULL) {
        if (err == RH_OK && roms->len > 0) {
            const RhRomFile *rom = g_ptr_array_index(roms, 0);
            stem = rh_str_stem(rh_str_basename(rom->filename));
        }
        g_ptr_array_unref(roms);
    }
    if (stem != NULL && stem[0] != '\0')
        return stem;
    g_free(stem);

    const gchar *name = game->name != NULL && game->name[0] != '\0'
        ? game->name : "media";
    stem = rh_str_sanitize_component(name);
    return stem != NULL && stem[0] != '\0' ? stem : g_strdup("media");
}

/* 媒体落点改名为「主 ROM 主干 + 源扩展名」，落在原类型目录下；补丁与
 * 普通文件保留源文件名。game 为 NULL 时按 fallback_name/game_dir 回落。 */
static void retarget_media_attachment(RhStore *store, RhImportPlanEntry *entry,
                                      const RhGame *game,
                                      const gchar *fallback_name)
{
    if (entry->attach_kind != RH_ATTACH_MEDIA || entry->attach_target == NULL ||
        entry->roms->len != 1)
        return;

    gchar *stem = game != NULL ? rh_import_media_stem(store, game) : NULL;
    if (stem == NULL) {
        const gchar *name = fallback_name;
        if ((name == NULL || name[0] == '\0') && game != NULL)
            name = game->name;
        stem = name != NULL && name[0] != '\0'
            ? rh_str_sanitize_component(name) : g_strdup("media");
    }

    const gchar *src = rh_str_basename(g_ptr_array_index(entry->roms, 0));
    gchar *ext = rh_str_extension(src);
    gchar *base = g_strconcat(stem, ext != NULL ? ext : "", NULL);
    gchar *subdir = g_path_get_dirname(entry->attach_target);
    gchar *target = g_strcmp0(subdir, ".") == 0
        ? g_strdup(base)
        : g_strconcat(subdir, "/", base, NULL);

    g_free(subdir);
    g_free(base);
    g_free(ext);
    g_free(stem);
    g_free(entry->attach_target);
    entry->attach_target = target;
}

gboolean rh_import_entry_assign_attachment_game(RhImportPlanEntry *entry,
                                                RhStore *store,
                                                const char *game_id)
{
    if (entry == NULL || entry->attach_kind == RH_ATTACH_NONE || store == NULL
        || game_id == NULL || game_id[0] == '\0')
        return FALSE;

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, game_id, &err);
    if (game == NULL || err != RH_OK) {
        rh_game_free(game);
        return FALSE;
    }

    g_free(entry->target_game_id);
    entry->target_game_id = g_strdup(game->id);
    g_free(entry->platform);
    entry->platform = g_strdup(game->platform);
    g_free(entry->game_dir);
    entry->game_dir = g_strdup(game->dir_path);
    entry->target_exists = TRUE;
    entry->ambiguous = FALSE;
    retarget_media_attachment(store, entry, game, NULL);
    rh_game_free(game);
    return TRUE;
}

gboolean rh_import_entry_assign_new_game(RhImportPlanEntry *entry,
                                         RhStore *store,
                                         const char *name,
                                         const char *platform,
                                         const char *root)
{
    if (entry == NULL || entry->attach_kind == RH_ATTACH_NONE
        || platform == NULL || platform[0] == '\0' || root == NULL)
        return FALSE;

    if (name != NULL && name[0] != '\0') {
        g_free(entry->name);
        entry->name = g_strdup(name);
    }
    g_free(entry->platform);
    entry->platform = g_strdup(platform);
    g_clear_pointer(&entry->target_game_id, g_free);
    entry->ambiguous = FALSE;
    g_free(entry->game_dir);
    entry->game_dir = NULL;
    entry->target_exists = FALSE;
    fill_game_dir(entry, root);

    /* 目标目录可能已有游戏（执行时并入它），此时媒体名要跟它的主 ROM 走。 */
    RhErr err = RH_OK;
    RhGame *existing = store != NULL && entry->game_dir != NULL
        ? store_game_get_by_dir(store, entry->game_dir, &err) : NULL;
    if (err != RH_OK)
        existing = NULL;
    retarget_media_attachment(store, entry, existing, entry->name);
    rh_game_free(existing);
    return TRUE;
}

/* ===========================================================================
 * 导入前查重（只读）
 * ========================================================================= */

/* source_path 在执行阶段定义，查重阶段先声明。 */
static gchar *source_path(const gchar *source_dir,
                          const RhImportPlanEntry *entry, GBytes *rel_raw);

static void import_dup_free(RhImportDup *dup)
{
    if (dup == NULL)
        return;
    g_free(dup->sha1);
    g_free(dup->existing_game_id);
    g_free(dup->existing_rel_path);
    g_free(dup->existing_filename);
    g_free(dup->existing_name);
    g_free(dup->existing_game_dir);
    g_free(dup);
}

static void import_dup_free_func(gpointer data)
{
    import_dup_free(data);
}

static const RhImportDup *find_dup(const RhImportPlanEntry *entry,
                                   guint rom_index)
{
    if (entry == NULL || entry->dups == NULL)
        return NULL;
    for (guint i = 0; i < entry->dups->len; i++) {
        const RhImportDup *dup = g_ptr_array_index(entry->dups, i);
        if (dup->rom_index == rom_index)
            return dup;
    }
    return NULL;
}

/* 条目内至少出现两个不同碟号才算多碟（与执行阶段的判定一致）。 */
static gboolean entry_is_multi_disc(const RhImportPlanEntry *entry)
{
    if (entry == NULL || entry->roms == NULL)
        return FALSE;
    gboolean seen[100] = {FALSE};
    int count = 0;
    for (guint i = 0; i < entry->roms->len; i++) {
        int disc = 0;
        if (rh_str_parse_disc(g_ptr_array_index(entry->roms, i), &disc) &&
            disc > 0 && disc < 100) {
            if (!seen[disc]) {
                seen[disc] = TRUE;
                count++;
            }
        }
    }
    return count >= 2;
}

void rh_import_dup_set_clear(RhImportDupSet *set)
{
    if (set == NULL)
        return;
    g_free(set->game_id);
    g_free(set->game_dir);
    g_free(set->game_name);
    memset(set, 0, sizeof *set);
}

gboolean rh_import_entry_dup_set(const RhImportPlanEntry *entry,
                                 RhImportDupSet *out)
{
    if (out == NULL)
        return FALSE;
    memset(out, 0, sizeof *out);
    if (entry == NULL || entry->dups == NULL || entry->dups->len == 0 ||
        entry->roms == NULL || !entry_is_multi_disc(entry))
        return FALSE;

    out->rom_total = entry->roms->len;
    out->dup_count = entry->dups->len;
    gchar *first_key = NULL;
    gboolean same_target = TRUE;
    gboolean all_library = TRUE;

    for (guint i = 0; i < entry->dups->len; i++) {
        const RhImportDup *dup = g_ptr_array_index(entry->dups, i);
        gchar *key = dup->existing_game_id != NULL
            ? g_strdup_printf("id:%s", dup->existing_game_id)
            : g_strdup_printf("dir:%s",
                              dup->existing_game_dir != NULL
                                  ? dup->existing_game_dir : "");
        if (first_key == NULL) {
            first_key = g_strdup(key);
            out->game_id = g_strdup(dup->existing_game_id);
            out->game_dir = g_strdup(dup->existing_game_dir);
            out->game_name = g_strdup(dup->existing_name);
            if (dup->existing_game_id == NULL || dup->from_batch)
                all_library = FALSE;
        } else {
            if (g_strcmp0(first_key, key) != 0)
                same_target = FALSE;
            if (dup->existing_game_id == NULL || dup->from_batch)
                all_library = FALSE;
        }
        g_free(key);
    }
    g_free(first_key);

    if (!same_target) {
        out->kind = RH_DUP_SET_PARTIAL_MULTI_GAME;
        g_clear_pointer(&out->game_id, g_free);
        g_clear_pointer(&out->game_dir, g_free);
        g_clear_pointer(&out->game_name, g_free);
        out->has_library_target = FALSE;
        return TRUE;
    }

    out->has_library_target = all_library;
    out->kind = out->dup_count >= out->rom_total
        ? RH_DUP_SET_ALL_SAME_GAME
        : RH_DUP_SET_PARTIAL_SAME_GAME;
    return TRUE;
}

/*
 * 附件查重：只比对目标游戏下同 kind 的附件（补丁/媒体），
 * 大小 + SHA1 完全相同才算重复；新游戏没有已有附件，自然不会重复。
 */
/* 附件在库里的落点是否真的还在磁盘上：记录还在、文件被手动删掉时，
 * 不能把重新导入判成“已存在”。 */
static gboolean attach_target_exists(const gchar *root,
                                     const RhImportPlanEntry *entry)
{
    if (root == NULL || entry->game_dir == NULL || entry->attach_target == NULL)
        return FALSE;
    gchar *full = g_build_filename(root, entry->game_dir, entry->attach_target,
                                   NULL);
    gboolean exists = g_file_test(full, G_FILE_TEST_EXISTS);
    g_free(full);
    return exists;
}

static gboolean attachment_is_duplicate(RhStore *store,
                                        const RhImportPlanEntry *entry,
                                        const gchar *source_dir,
                                        const gchar *root)
{
    if (entry->attach_kind == RH_ATTACH_NONE || entry->roms->len != 1)
        return FALSE;

    RhErr err = RH_OK;
    RhGame *game = NULL;
    if (entry->target_game_id != NULL) {
        game = store_game_get(store, entry->target_game_id, &err);
    } else if (entry->game_dir != NULL) {
        game = store_game_get_by_dir(store, entry->game_dir, &err);
    }
    if (err != RH_OK || game == NULL) {
        rh_game_free(game);
        return FALSE;
    }

    const gchar *kind = entry->attach_kind == RH_ATTACH_PATCH
        ? "patcher" : entry->attach_media_kind;
    if (kind == NULL) {
        rh_game_free(game);
        return FALSE;
    }

    gchar *src = source_path(source_dir, entry,
                             g_ptr_array_index(entry->roms_raw, 0));
    if (src == NULL) {
        rh_game_free(game);
        return FALSE;
    }

    gboolean duplicate = FALSE;
    RhHashResult hash;
    RhHashOptions opts = { .flags = RH_HASH_SHA1 };
    if (rh_hash_file(src, &opts, &hash) == RH_OK && hash.has_sha1) {
        GPtrArray *media = store_media_for_game(store, game->id, kind, &err);
        if (media != NULL) {
            for (guint i = 0; i < media->len; i++) {
                RhMediaFile *m = g_ptr_array_index(media, i);
                if (m->has_size && m->size == (gint64)hash.size
                    && m->sha1 != NULL && g_strcmp0(m->sha1, hash.sha1) == 0) {
                    duplicate = attach_target_exists(root, entry);
                    break;
                }
            }
            g_ptr_array_unref(media);
        }
    }
    g_free(src);
    rh_game_free(game);
    return duplicate;
}

/* 本批次已处理的来源 ROM，用于发现批次内部重复。 */
typedef struct {
    gchar  *platform;
    gchar  *whole_sha1;
    gchar  *canon_sha1;
    gchar  *entry_name;
    gchar  *game_dir;
    gchar  *filename;
} BatchSeen;

static void batch_seen_free(gpointer data)
{
    BatchSeen *seen = data;
    if (seen == NULL)
        return;
    g_free(seen->platform);
    g_free(seen->whole_sha1);
    g_free(seen->canon_sha1);
    g_free(seen->entry_name);
    g_free(seen->game_dir);
    g_free(seen->filename);
    g_free(seen);
}

static RhImportDup *import_dup_from_match(const gchar *rel,
                                          const RhDupMember *match)
{
    RhImportDup *dup = g_new0(RhImportDup, 1);
    dup->sha1 = g_strdup(match->sha1);
    dup->existing_game_id = g_strdup(match->game_id);
    dup->existing_game_dir = g_strdup(match->dir_path);
    dup->existing_rel_path = g_strdup_printf("%s/%s", match->dir_path,
                                             match->filename);
    dup->existing_filename = g_strdup(match->filename);
    dup->existing_name = g_strdup(match->game_name);
    dup->size = match->size;
    dup->same_name = g_strcmp0(rh_str_basename(rel),
                               rh_str_basename(match->filename)) == 0;
    gchar *stem_a = rh_str_stem(rel);
    gchar *stem_b = rh_str_stem(match->filename);
    dup->similarity = stem_a != NULL && stem_b != NULL
        ? rh_str_similarity(stem_a, stem_b) : 0;
    g_free(stem_a);
    g_free(stem_b);
    dup->action = RH_DUP_IGNORE;
    return dup;
}

static RhImportDup *import_dup_from_batch(const gchar *rel,
                                          const BatchSeen *seen,
                                          const gchar *sha1, gint64 size)
{
    RhImportDup *dup = g_new0(RhImportDup, 1);
    const gchar *seen_base = rh_str_basename(seen->filename);
    dup->sha1 = g_strdup(sha1);
    dup->existing_game_dir = g_strdup(seen->game_dir);
    dup->existing_rel_path = g_strdup_printf("%s/%s", seen->game_dir,
                                             seen_base);
    dup->existing_filename = g_strdup(seen_base);
    dup->existing_name = g_strdup(seen->entry_name);
    dup->from_batch = TRUE;
    dup->size = size;
    dup->same_name = g_strcmp0(rh_str_basename(rel), seen_base) == 0;
    gchar *stem_a = rh_str_stem(rel);
    gchar *stem_b = rh_str_stem(seen_base);
    dup->similarity = stem_a != NULL && stem_b != NULL
        ? rh_str_similarity(stem_a, stem_b) : 0;
    g_free(stem_a);
    g_free(stem_b);
    dup->action = RH_DUP_IGNORE;
    return dup;
}

static gboolean batch_seen_matches(const BatchSeen *seen, const gchar *platform,
                                   const gchar *whole_sha1,
                                   const gchar *canon_sha1)
{
    if (g_strcmp0(seen->platform, platform) != 0)
        return FALSE;
    return rh_dedup_hashes_overlap(seen->whole_sha1, seen->canon_sha1,
                                   whole_sha1, canon_sha1);
}

static gboolean dup_entry_candidate(const RhImportPlanEntry *entry)
{
    return !entry->is_patch_bundle && entry->platform != NULL
        && entry->game_dir != NULL && entry->roms != NULL
        && entry->roms->len > 0;
}

RhErr rh_import_plans_detect_duplicates_full(GPtrArray *plans, RhStore *store,
                                             const char *root,
                                             const RhPlatformRules *rules,
                                             RhImportDupProgressFn progress,
                                             gpointer user_data,
                                             RhErr *out_err)
{
    (void)rules;
    if (out_err != NULL)
        *out_err = RH_OK;
    if (plans == NULL || store == NULL || root == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return RH_ERR_INVALID;
    }

    guint total = 0;
    for (guint p = 0; p < plans->len; p++) {
        RhImportPlan *plan = g_ptr_array_index(plans, p);
        if (plan == NULL)
            continue;
        for (guint e = 0; e < plan->entries->len; e++) {
            RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, e);
            if (dup_entry_candidate(entry) &&
                entry->attach_kind == RH_ATTACH_NONE)
                total += entry->roms->len;
        }
    }
    guint done = 0;
    GPtrArray *seen = g_ptr_array_new_with_free_func(batch_seen_free);

    for (guint p = 0; p < plans->len; p++) {
        RhImportPlan *plan = g_ptr_array_index(plans, p);
        if (plan == NULL)
            continue;
        for (guint e = 0; e < plan->entries->len; e++) {
            RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, e);
            if (entry->dups != NULL)
                g_ptr_array_remove_range(entry->dups, 0, entry->dups->len);
            entry->attach_duplicate = FALSE;
            entry->dup_set_action = RH_DUP_IGNORE;
            entry->dup_set_skip = FALSE;
            entry->dup_set_fill = FALSE;
            g_clear_pointer(&entry->dup_set_target_game_id, g_free);
            g_clear_pointer(&entry->dup_set_target_game_dir, g_free);
            g_clear_pointer(&entry->dup_set_target_game_name, g_free);
            if (plan->source_dir == NULL || !dup_entry_candidate(entry))
                continue;

            /* 附件：单独做内容查重，不进入 ROM 查重流程。 */
            if (entry->attach_kind != RH_ATTACH_NONE) {
                entry->attach_duplicate = attachment_is_duplicate(
                    store, entry, plan->source_dir, root);
                continue;
            }

            for (guint i = 0; i < entry->roms->len; i++) {
                const gchar *rel = g_ptr_array_index(entry->roms, i);
                if (progress != NULL
                    && !progress(done, total, rh_str_basename(rel),
                                 user_data)) {
                    g_ptr_array_unref(seen);
                    if (out_err != NULL)
                        *out_err = RH_ERR_CANCELLED;
                    return RH_ERR_CANCELLED;
                }
                done++;

                GBytes *raw = i < entry->roms_raw->len
                    ? g_ptr_array_index(entry->roms_raw, i) : NULL;
                gchar *src = source_path(plan->source_dir, entry, raw);
                if (src == NULL)
                    continue;

                RhDupMember *match = NULL;
                gchar *whole_sha1 = NULL;
                gchar *canon_sha1 = NULL;
                gint64 size = 0;
                RhErr err = rh_dedup_check_file_ex(
                    store, root, src, entry->platform, rel, rules, &match,
                    &whole_sha1, &canon_sha1, &size);
                g_free(src);
                if (err != RH_OK) {
                    rh_dup_member_free(match);
                    g_free(whole_sha1);
                    g_free(canon_sha1);
                    if (err == RH_ERR_DB || err == RH_ERR_INVALID) {
                        g_ptr_array_unref(seen);
                        if (out_err != NULL)
                            *out_err = err;
                        return err;
                    }
                    continue;
                }

                RhImportDup *dup = NULL;
                if (match != NULL) {
                    /* 库内已有同内容文件优先于本批次重复。 */
                    dup = import_dup_from_match(rel, match);
                    dup->rom_index = i;
                } else {
                    for (guint s = 0; s < seen->len; s++) {
                        BatchSeen *item = g_ptr_array_index(seen, s);
                        if (batch_seen_matches(item, entry->platform,
                                               whole_sha1, canon_sha1)) {
                            dup = import_dup_from_batch(
                                rel, item,
                                canon_sha1 != NULL ? canon_sha1 : whole_sha1,
                                size);
                            dup->rom_index = i;
                            break;
                        }
                    }
                }
                if (dup != NULL)
                    g_ptr_array_add(entry->dups, dup);

                BatchSeen *record = g_new0(BatchSeen, 1);
                record->platform = g_strdup(entry->platform);
                record->whole_sha1 = g_strdup(whole_sha1);
                record->canon_sha1 = g_strdup(canon_sha1);
                record->entry_name = g_strdup(entry->name);
                record->game_dir = g_strdup(entry->game_dir);
                record->filename = g_strdup(rel);
                g_ptr_array_add(seen, record);

                rh_dup_member_free(match);
                g_free(whole_sha1);
                g_free(canon_sha1);
            }
        }
    }
    g_ptr_array_unref(seen);
    return RH_OK;
}

RhErr rh_import_plan_detect_duplicates(RhImportPlan *plan, RhStore *store,
                                       const char *root,
                                       const RhPlatformRules *rules,
                                       RhErr *out_err)
{
    return rh_import_plan_detect_duplicates_full(plan, store, root, rules, NULL,
                                                 NULL, out_err);
}

RhErr rh_import_plan_detect_duplicates_full(RhImportPlan *plan, RhStore *store,
                                            const char *root,
                                            const RhPlatformRules *rules,
                                            RhImportDupProgressFn progress,
                                            gpointer user_data,
                                            RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (plan == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return RH_ERR_INVALID;
    }
    GPtrArray *plans = g_ptr_array_new();
    g_ptr_array_add(plans, plan);
    RhErr err = rh_import_plans_detect_duplicates_full(
        plans, store, root, rules, progress, user_data, out_err);
    g_ptr_array_unref(plans);
    return err;
}

gboolean rh_import_dup_set_action(RhImportPlanEntry *entry, guint rom_index,
                                  RhDupAction action)
{
    if (entry == NULL || entry->dups == NULL)
        return FALSE;
    if (action != RH_DUP_IGNORE && action != RH_DUP_SEPARATE &&
        action != RH_DUP_MERGE && action != RH_DUP_OVERWRITE)
        return FALSE;

    for (guint i = 0; i < entry->dups->len; i++) {
        RhImportDup *dup = g_ptr_array_index(entry->dups, i);
        if (dup->rom_index == rom_index) {
            /* 本批次内部重复没有库内旧文件可覆盖。 */
            if (dup->from_batch && action == RH_DUP_OVERWRITE)
                return FALSE;
            dup->action = action;
            return TRUE;
        }
    }
    return FALSE;
}

gboolean rh_import_entry_set_dup_action(RhImportPlanEntry *entry,
                                        RhDupAction action)
{
    RhImportDupSet set;
    if (!rh_import_entry_dup_set(entry, &set))
        return FALSE;

    gboolean allowed = FALSE;
    switch (set.kind) {
    case RH_DUP_SET_ALL_SAME_GAME:
        if (action == RH_DUP_IGNORE || action == RH_DUP_SEPARATE ||
            action == RH_DUP_MERGE)
            allowed = TRUE;
        else if (action == RH_DUP_OVERWRITE && set.has_library_target)
            allowed = TRUE;
        break;
    case RH_DUP_SET_PARTIAL_SAME_GAME:
        if (action == RH_DUP_IGNORE || action == RH_DUP_SEPARATE ||
            action == RH_DUP_FILL)
            allowed = TRUE;
        break;
    case RH_DUP_SET_PARTIAL_MULTI_GAME:
        if (action == RH_DUP_IGNORE || action == RH_DUP_SEPARATE)
            allowed = TRUE;
        break;
    default:
        break;
    }
    if (!allowed) {
        rh_import_dup_set_clear(&set);
        return FALSE;
    }

    entry->dup_set_action = action;
    entry->dup_set_skip = FALSE;
    entry->dup_set_fill = FALSE;
    g_clear_pointer(&entry->dup_set_target_game_id, g_free);
    g_clear_pointer(&entry->dup_set_target_game_dir, g_free);
    g_clear_pointer(&entry->dup_set_target_game_name, g_free);

    for (guint i = 0; i < entry->dups->len; i++) {
        RhImportDup *dup = g_ptr_array_index(entry->dups, i);
        dup->action = (action == RH_DUP_IGNORE || action == RH_DUP_FILL)
            ? RH_DUP_IGNORE
            : action;
    }
    if (action == RH_DUP_IGNORE) {
        entry->dup_set_skip = TRUE;
    } else if (action == RH_DUP_FILL) {
        entry->dup_set_fill = TRUE;
        entry->dup_set_target_game_id = g_strdup(set.game_id);
        entry->dup_set_target_game_dir = g_strdup(set.game_dir);
        entry->dup_set_target_game_name = g_strdup(set.game_name);
    }
    rh_import_dup_set_clear(&set);
    return TRUE;
}

/* ===========================================================================
 * 执行阶段
 * ========================================================================= */

typedef struct {
    gchar *src;   /* 来源显示名（basename）；NULL 表示生成物（如 m3u） */
    gchar *dst;   /* 最终落盘的完整路径 */
} WriteMapping;

typedef struct {
    GPtrArray *files;   /* gchar*：本次落盘的最终路径 */
    GPtrArray *dirs;    /* gchar*：本次真正创建的目录，按创建顺序 */
    GPtrArray *maps;    /* WriteMapping*：来源 → 落盘名，供结果详情逐行展示 */
} EntryWrites;

static void write_mapping_free(gpointer data)
{
    WriteMapping *map = data;
    if (map == NULL)
        return;
    g_free(map->src);
    g_free(map->dst);
    g_free(map);
}

static void entry_writes_init(EntryWrites *writes)
{
    writes->files = g_ptr_array_new_with_free_func(g_free);
    writes->dirs = g_ptr_array_new_with_free_func(g_free);
    writes->maps = g_ptr_array_new_with_free_func(write_mapping_free);
}

/* 释放列表；rollback 为 TRUE 时先删文件，再从深到浅删本次创建的目录。 */
static void entry_writes_free(EntryWrites *writes, gboolean rollback)
{
    if (writes->files != NULL) {
        if (rollback) {
            for (gint i = (gint)writes->files->len - 1; i >= 0; i--)
                g_remove(g_ptr_array_index(writes->files, i));
        }
        g_ptr_array_free(writes->files, TRUE);
        writes->files = NULL;
    }
    if (writes->dirs != NULL) {
        if (rollback) {
            for (gint i = (gint)writes->dirs->len - 1; i >= 0; i--)
                g_rmdir(g_ptr_array_index(writes->dirs, i));
        }
        g_ptr_array_free(writes->dirs, TRUE);
        writes->dirs = NULL;
    }
    if (writes->maps != NULL) {
        g_ptr_array_free(writes->maps, TRUE);
        writes->maps = NULL;
    }
}

/* 只创建缺失的层级，并记录本次真正创建的目录，回滚时不误删已有目录。 */
static void ensure_dir(const gchar *dir, EntryWrites *writes)
{
    if (g_file_test(dir, G_FILE_TEST_IS_DIR))
        return;
    gchar *parent = g_path_get_dirname(dir);
    if (g_strcmp0(parent, dir) != 0)
        ensure_dir(parent, writes);
    g_free(parent);
    if (g_mkdir(dir, 0755) == 0)
        g_ptr_array_add(writes->dirs, g_strdup(dir));
}

static gchar *native_from_raw(const gchar *dir, GBytes *raw)
{
    if (raw == NULL)
        return g_strdup(dir);
    gsize len = 0;
    const gchar *data = g_bytes_get_data(raw, &len);
    if (len == 0)
        return g_strdup(dir);

    RhFName *name = rh_fname_from_bytes(data, (gssize)len);
    if (name == NULL)
        return NULL;
    gchar *native = rh_fname_native_name(name);
    gchar *full = native != NULL ? g_build_filename(dir, native, NULL) : NULL;
    g_free(native);
    rh_fname_free(name);
    return full;
}

static gchar *source_path(const gchar *source_dir,
                          const RhImportPlanEntry *entry, GBytes *rel_raw)
{
    gchar *base = native_from_raw(source_dir, entry->source_subdir_raw);
    if (base == NULL)
        return NULL;
    gchar *full = native_from_raw(base, rel_raw);
    g_free(base);
    return full;
}

static gchar *target_path(const RhImportExecOptions *options,
                          const gchar *game_dir, const gchar *filename)
{
    return g_build_filename(options->root, game_dir, filename, NULL);
}

static gchar *patch_relative_path(const gchar *filename)
{
    return g_strconcat("patcher/", filename, NULL);
}

static GBytes *patch_relative_raw(GBytes *raw)
{
    if (raw == NULL)
        return NULL;
    GBytes *dir = g_bytes_new_static("patcher", 7);
    GBytes *joined = rh_fname_join_raw(dir, raw);
    g_bytes_unref(dir);
    return joined;
}

/*
 * 复制到同目录临时名，成功后原子改名。CRC32 与 SHA1 在复制过程中顺带算出，
 * 不额外读盘；out_canon 非 NULL 时按容器头规则再算一份去头 SHA1。
 * src 为平台原生路径，dst 为 UTF-8。
 */
static RhErr copy_one(const gchar *src, const gchar *dst,
                      guint32 *out_crc, gint64 *out_size,
                      gchar **out_sha1, gchar **out_canon,
                      guint32 *out_canon_crc, gint64 *out_canon_size,
                      gchar **out_error)
{
    if (out_sha1 != NULL)
        *out_sha1 = NULL;
    if (out_canon != NULL)
        *out_canon = NULL;
    if (out_canon_crc != NULL)
        *out_canon_crc = 0;
    if (out_canon_size != NULL)
        *out_canon_size = 0;

    FILE *in = g_fopen(src, "rb");
    if (in == NULL) {
        *out_error = g_strdup_printf("无法读取来源：%s", g_strerror(errno));
        return RH_ERR_IO;
    }

    gchar *tmp = g_strdup_printf("%s.romham-part", dst);
    FILE *out = g_fopen(tmp, "wb");
    if (out == NULL) {
        *out_error = g_strdup_printf("无法创建目标：%s", g_strerror(errno));
        fclose(in);
        g_free(tmp);
        return RH_ERR_IO;
    }

    guint64 skip = 0;
    if (out_canon != NULL) {
        GStatBuf st;
        if (g_stat(src, &st) == 0 && S_ISREG(st.st_mode))
            rh_dedup_header_skip(src, rh_str_basename(dst), (gint64)st.st_size,
                                 &skip);
    }

    GChecksum *sha1 = (out_sha1 != NULL || out_canon != NULL)
        ? g_checksum_new(G_CHECKSUM_SHA1) : NULL;
    GChecksum *canon = (out_canon != NULL && skip > 0)
        ? g_checksum_new(G_CHECKSUM_SHA1) : NULL;

    guchar buffer[64 * 1024];
    guint32 crc = (guint32)crc32(0L, Z_NULL, 0);
    guint32 canon_crc = (guint32)crc32(0L, Z_NULL, 0);
    gint64 total = 0;
    gboolean ok = TRUE;
    for (;;) {
        size_t n = fread(buffer, 1, sizeof buffer, in);
        if (n > 0) {
            crc = (guint32)crc32(crc, buffer, (uInt)n);
            if (sha1 != NULL)
                g_checksum_update(sha1, buffer, n);
            if (canon != NULL) {
                gint64 local = (gint64)skip - total;
                if (local < 0)
                    local = 0;
                if ((gint64)n > local) {
                    g_checksum_update(canon, buffer + local,
                                      n - (gsize)local);
                    canon_crc = (guint32)crc32(canon_crc, buffer + local,
                                               (uInt)(n - (gsize)local));
                }
            }
            if (fwrite(buffer, 1, n, out) != n) {
                ok = FALSE;
                break;
            }
            total += (gint64)n;
        }
        if (n < sizeof buffer) {
            if (ferror(in))
                ok = FALSE;
            break;
        }
    }
    if (fclose(out) != 0)
        ok = FALSE;
    if (fclose(in) != 0)
        ok = FALSE;
    if (ok && g_rename(tmp, dst) != 0) {
        *out_error = g_strdup_printf("改名失败：%s", g_strerror(errno));
        ok = FALSE;
    }
    if (!ok) {
        g_remove(tmp);
        if (*out_error == NULL)
            *out_error = g_strdup("写入目标文件失败");
    }
    g_free(tmp);

    if (!ok) {
        if (sha1 != NULL)
            g_checksum_free(sha1);
        if (canon != NULL)
            g_checksum_free(canon);
        return RH_ERR_IO;
    }

    *out_crc = crc;
    *out_size = total;
    if (out_sha1 != NULL && sha1 != NULL)
        *out_sha1 = g_strdup(g_checksum_get_string(sha1));
    if (out_canon != NULL) {
        const gchar *digest = canon != NULL
            ? g_checksum_get_string(canon) : g_checksum_get_string(sha1);
        *out_canon = g_strdup(digest);
    }
    if (out_canon_crc != NULL)
        *out_canon_crc = canon != NULL ? canon_crc : crc;
    if (out_canon_size != NULL) {
        gint64 value = total - (gint64)skip;
        *out_canon_size = value > 0 ? value : total;
    }
    if (sha1 != NULL)
        g_checksum_free(sha1);
    if (canon != NULL)
        g_checksum_free(canon);
    return RH_OK;
}

static gchar *new_game_id(RhStore *store)
{
    for (int attempt = 0; attempt < 64; attempt++) {
        gchar *id = g_strdup_printf("%08x", g_random_int());
        RhErr err = RH_OK;
        if (!store_game_id_exists(store, id, &err))
            return err == RH_OK ? id : NULL;
        g_free(id);
        if (err != RH_OK)
            return NULL;
    }
    return NULL;
}

static gboolean name_is_archive(const RhPlatformRules *rules, const gchar *filename)
{
    RhClassifyResult *result = rh_classify_file(rules, filename);
    gboolean archive = result != NULL && result->kind == RH_CLASSIFY_ARCHIVE;
    rh_classify_result_free(result);
    return archive;
}

/*
 * 压缩包里只有一个 ROM 条目时返回它的显示名。
 *
 * DAT 记录的是包内 ROM 本身的哈希，压缩包的整包哈希对不上；单 ROM 包
 * （No-Intro 的常见形态）能把包内摘要当作内容摘要。多文件包（街机 ZIP、
 * 补丁集合）无法确定「主 ROM」，返回 NULL 表示不做 DAT 比对。
 */
static gchar *archive_single_rom_entry(const RhPlatformRules *rules,
                                       const gchar *archive_path)
{
    RhArchiveList *list = NULL;
    if (rh_archive_list(archive_path, &list) != RH_OK || list == NULL)
        return NULL;

    gchar *found = NULL;
    for (guint i = 0; i < list->entries->len; i++) {
        RhArchiveEntry *item = g_ptr_array_index(list->entries, i);
        if (item->is_dir)
            continue;
        RhClassifyResult *result = rh_classify_file(rules, item->pathname);
        gboolean is_rom = result != NULL && result->kind == RH_CLASSIFY_ROM;
        rh_classify_result_free(result);
        if (!is_rom)
            continue;
        if (found != NULL) {
            g_free(found);
            found = NULL;
            break;
        }
        found = g_strdup(item->pathname);
    }
    rh_archive_list_free(list);
    return found;
}

/* 通用补丁扩展名；其余被判为补丁的视为平台专属（如 .ips32）。 */
static gboolean patch_ext_is_generic(const gchar *ext)
{
    static const gchar *const generic[] = {
        ".ips", ".bps", ".ups", ".ppf", ".xdelta", ".xdelta3", ".patch"
    };
    for (gsize i = 0; i < G_N_ELEMENTS(generic); i++) {
        if (g_strcmp0(ext, generic[i]) == 0)
            return TRUE;
    }
    return FALSE;
}

static gchar *patch_type_for(const GPtrArray *patches)
{
    if (patches == NULL || patches->len == 0)
        return g_strdup("");

    gboolean generic = FALSE;
    gboolean platform = FALSE;
    for (guint i = 0; i < patches->len; i++) {
        gchar *ext = rh_str_extension(g_ptr_array_index(patches, i));
        if (ext == NULL) {
            platform = TRUE;
        } else if (patch_ext_is_generic(ext)) {
            generic = TRUE;
        } else {
            platform = TRUE;
        }
        g_free(ext);
    }
    if (generic && platform)
        return g_strdup("mixed");
    return g_strdup(generic ? "generic" : "platform");
}

static void merge_patch_type(RhGame *game, const GPtrArray *patches)
{
    gchar *incoming = patch_type_for(patches);
    const gchar *current = game->patch_type != NULL ? game->patch_type : "";
    if (current[0] == '\0') {
        g_free(game->patch_type);
        game->patch_type = incoming;
        return;
    }
    if (incoming[0] != '\0' && g_strcmp0(current, incoming) != 0) {
        g_free(game->patch_type);
        game->patch_type = g_strdup("mixed");
    }
    g_free(incoming);
}

static gchar *m3u_name_for(const RhImportPlanEntry *entry)
{
    gchar *safe = rh_str_sanitize_component(entry->name);
    gchar *name = g_strconcat(safe, ".m3u", NULL);
    g_free(safe);
    return name;
}

static RhErr write_text_atomic(const gchar *dst, const gchar *text,
                              gchar **out_error)
{
    gchar *tmp = g_strdup_printf("%s.romham-part", dst);
    if (!g_file_set_contents(tmp, text, -1, NULL)) {
        *out_error = g_strdup("写入 m3u 失败");
        g_free(tmp);
        return RH_ERR_IO;
    }
    if (g_rename(tmp, dst) != 0) {
        *out_error = g_strdup_printf("m3u 改名失败：%s", g_strerror(errno));
        g_remove(tmp);
        g_free(tmp);
        return RH_ERR_IO;
    }
    g_free(tmp);
    return RH_OK;
}

/* 用一组摘要探测 DAT，唯一命中就回填并返回 TRUE。 */
static gboolean probe_dat(RhStore *store, const RhImportPlanEntry *entry,
                          RhRomFile *rom, RhGame *game, guint32 crc,
                          const gchar *sha1, gint64 size)
{
    RhHashResult hash;
    memset(&hash, 0, sizeof hash);
    hash.size = (guint64)size;
    hash.has_crc32 = TRUE;
    hash.crc32 = crc;
    if (sha1 != NULL && sha1[0] != '\0' && strlen(sha1) == 40) {
        hash.has_sha1 = TRUE;
        g_strlcpy(hash.sha1, sha1, sizeof hash.sha1);
    }

    GPtrArray *matches = NULL;
    RhErr err = RH_OK;
    RhDatMatchKind kind = rh_dat_match(store, &hash, entry->platform,
                                       &matches, &err);
    gboolean matched = FALSE;
    if (kind == RH_DAT_MATCH_UNIQUE && matches != NULL && matches->len == 1) {
        RhDatMatch *match = g_ptr_array_index(matches, 0);
        rom->dat_id = match->dat_id;
        if (match->entry->rom_name != NULL)
            rom->dat_name = g_strdup(match->entry->rom_name);
        /* DAT 描述的是标准 ROM（压缩包时是包内文件），不能覆盖磁盘文件的
         * 真实整文件摘要，否则 zip 会变成「整包 CRC + 包内 SHA1」的混合行，
         * 再次导入时按整包 SHA1 查重永远命不中。只在原值为空时补全。 */
        if (rom->sha1 == NULL && match->entry->sha1 != NULL)
            rom->sha1 = g_strdup(match->entry->sha1);
        if (rom->md5 == NULL && match->entry->md5 != NULL)
            rom->md5 = g_strdup(match->entry->md5);
        if (game->dat_source == NULL)
            game->dat_source = g_strdup(match->dat_name);
        /* 唯一命中即写入校验结论：主列表「DAT 校验」列读的就是这个字段，
         * 只回填 dat_id/dat_name 而不改 rom_status 会一直显示「未校验」。 */
        if (match->entry->status != NULL
            && g_ascii_strcasecmp(match->entry->status, "baddump") == 0) {
            g_free(game->rom_status);
            game->rom_status = g_strdup("baddump");
        } else {
            g_free(game->rom_status);
            game->rom_status = g_strdup("good");
        }
        matched = TRUE;
    }
    if (matches != NULL)
        g_ptr_array_unref(matches);
    return matched;
}

/* 先用整文件摘要、再用去头/包内内容摘要各探一次。
 *
 * 两套口径都真实存在：No-Intro 收录去头内容，libretro 的「iNES 带头 dump
 * 补充清单」收录的却是带头文件；压缩包 DAT 描述的又是包内 ROM。只按其中
 * 一种比对，另一类 ROM 就会永远显示「未校验」。 */
static void match_rom(RhStore *store, const RhImportPlanEntry *entry,
                      RhRomFile *rom, RhGame *game,
                      guint32 crc, const gchar *sha1, gint64 size,
                      guint32 canon_crc, const gchar *canon_sha1,
                      gint64 canon_size)
{
    if (probe_dat(store, entry, rom, game, crc, sha1, size))
        return;

    gboolean same = canon_crc == crc && canon_size == size
        && g_strcmp0(canon_sha1, sha1) == 0;
    if (!same)
        probe_dat(store, entry, rom, game, canon_crc, canon_sha1, canon_size);
}

static void remember_file(EntryWrites *writes, const gchar *path)
{
    g_ptr_array_add(writes->files, g_strdup(path));
}

static void remember_mapping(EntryWrites *writes, const gchar *src,
                             const gchar *dst)
{
    if (writes == NULL || writes->maps == NULL || dst == NULL)
        return;
    WriteMapping *map = g_new0(WriteMapping, 1);
    map->src = src != NULL && src[0] != '\0' ? g_strdup(src) : NULL;
    map->dst = g_strdup(dst);
    g_ptr_array_add(writes->maps, map);
}

/* 把落盘完整路径换算成相对游戏目录的 '/' 路径。 */
static gchar *written_relative(const RhImportExecOptions *options,
                               const gchar *game_dir, const gchar *full)
{
    gchar *prefix = game_dir != NULL && game_dir[0] != '\0'
        ? g_build_filename(options->root, game_dir, NULL)
        : g_strdup(options->root);
    const gsize plen = strlen(prefix);
    const gchar *rel = full;
    if (g_str_has_prefix(full, prefix)) {
        const gchar *rest = full + plen;
        if (*rest == G_DIR_SEPARATOR || *rest == '/')
            rel = rest + 1;
    }
    gchar *out = g_strdup(rel);
    for (gchar *p = out; *p != '\0'; p++) {
        if (*p == '\\' || *p == '/')
            *p = '/';
    }
    g_free(prefix);
    return out;
}

/* 本次条目实际落盘的文件名（相对游戏目录，统一用 '/'），写进 job_items
 * 的 message 供导入结果逐条显示。带结构化映射时以 RH_WRITES_MAGIC 开头：
 * 每行 "源名\t入库名"，生成物（m3u）源名为空；单行时 GUI 仍按旧格式显示。 */
static gchar *import_written_names(const RhImportExecOptions *options,
                                   const gchar *game_dir,
                                   const EntryWrites *writes)
{
    if (writes == NULL)
        return NULL;
    if ((writes->files == NULL || writes->files->len == 0) &&
        (writes->maps == NULL || writes->maps->len == 0))
        return NULL;

    if (writes->maps != NULL && writes->maps->len > 0) {
        GString *out = g_string_new(RH_WRITES_MAGIC "\n");
        for (guint i = 0; i < writes->maps->len; i++) {
            const WriteMapping *map = g_ptr_array_index(writes->maps, i);
            gchar *rel = written_relative(options, game_dir, map->dst);
            if (map->src != NULL && map->src[0] != '\0') {
                gchar *src = g_strdup(map->src);
                for (gchar *p = src; *p != '\0'; p++) {
                    if (*p == '\\' || *p == '/')
                        *p = '/';
                }
                g_string_append_printf(out, "%s\t%s\n", src, rel);
                g_free(src);
            } else {
                g_string_append_printf(out, "\t%s\n", rel);
            }
            g_free(rel);
        }
        return g_string_free(out, FALSE);
    }

    GString *out = g_string_new(NULL);
    guint shown = 0;
    for (guint i = 0; i < writes->files->len; i++) {
        if (shown >= 6) {
            g_string_append(out, "…");
            break;
        }
        if (out->len > 0)
            g_string_append(out, ", ");
        gchar *rel = written_relative(
            options, game_dir, g_ptr_array_index(writes->files, i));
        g_string_append(out, rel);
        g_free(rel);
        shown++;
    }
    if (out->len == 0) {
        g_string_free(out, TRUE);
        return NULL;
    }
    return g_string_free(out, FALSE);
}

static void remove_tree(const gchar *path)
{
    GDir *dir = g_dir_open(path, 0, NULL);
    if (dir != NULL) {
        const gchar *name;
        while ((name = g_dir_read_name(dir)) != NULL) {
            gchar *child = g_build_filename(path, name, NULL);
            if (g_file_test(child, G_FILE_TEST_IS_DIR))
                remove_tree(child);
            else
                g_remove(child);
            g_free(child);
        }
        g_dir_close(dir);
    }
    g_rmdir(path);
}

/* 作业条目在库里的稳定标识：目录条目用子目录名，顶层文件用文件名。 */
static const gchar *entry_label(const RhImportPlanEntry *entry)
{
    /* 附件用来源文件名做标签：挂到新游戏时 entry->name 已被改成游戏名，
     * 同批多个附件的标签会撞在一起，结果列表也就分不清是哪个文件。 */
    if (entry->attach_kind != RH_ATTACH_NONE && entry->roms->len == 1) {
        const gchar *base =
            rh_str_basename(g_ptr_array_index(entry->roms, 0));
        if (base != NULL && *base != '\0')
            return base;
    }
    if (entry->source_subdir != NULL && *entry->source_subdir != '\0')
        return entry->source_subdir;
    return entry->name != NULL ? entry->name : "";
}

static void mark_job_item(RhStore *store, const RhImportExecOptions *options,
                          guint seq, const RhImportPlanEntry *entry,
                          const gchar *state, const gchar *target_id,
                          const gchar *message)
{
    if (options->job_id <= 0)
        return;
    store_job_item_set(store, options->job_id, (int)seq, entry_label(entry),
                       "import", entry->platform, target_id, state, message);
}

typedef enum {
    ENTRY_IMPORTED,
    ENTRY_SKIPPED,
    ENTRY_FAILED
} EntryOutcome;

static EntryOutcome execute_patch_bundle(RhStore *store,
                                         const RhImportPlanEntry *entry,
                                         const RhImportExecOptions *options,
                                         guint seq, gchar **out_message)
{
    if (entry->target_game_id == NULL) {
        *out_message = g_strdup("纯补丁包未指定归属游戏");
        return ENTRY_SKIPPED;
    }
    if (entry->roms->len != 1 || entry->patches->len == 0) {
        *out_message = g_strdup("纯补丁包没有可导入的补丁");
        return ENTRY_SKIPPED;
    }

    RhErr err = RH_OK;
    RhGame *game = store_game_get(store, entry->target_game_id, &err);
    if (err != RH_OK) {
        *out_message = g_strdup(rh_err_str(err));
        rh_game_free(game);
        return ENTRY_FAILED;
    }
    if (game == NULL) {
        *out_message = g_strdup("归属游戏不存在");
        return ENTRY_FAILED;
    }

    /* 任一目标已存在就整包跳过，不覆盖已有补丁。 */
    for (guint i = 0; i < entry->patches->len; i++) {
        gchar *relative = patch_relative_path(g_ptr_array_index(entry->patches, i));
        gchar *dst = g_build_filename(options->root, game->dir_path, relative, NULL);
        g_free(relative);
        gboolean exists = g_file_test(dst, G_FILE_TEST_EXISTS);
        g_free(dst);
        if (exists) {
            *out_message = g_strdup("目标补丁文件已存在");
            rh_game_free(game);
            return ENTRY_SKIPPED;
        }
    }

    gchar *archive = source_path(options->source_dir, entry,
                                 g_ptr_array_index(entry->roms_raw, 0));
    if (archive == NULL) {
        *out_message = g_strdup("来源补丁包无法在当前平台定位");
        rh_game_free(game);
        return ENTRY_FAILED;
    }

    gchar *temp_dir = g_dir_make_tmp("romham-patches-XXXXXX", NULL);
    if (temp_dir == NULL) {
        *out_message = g_strdup("无法创建补丁临时目录");
        g_free(archive);
        rh_game_free(game);
        return ENTRY_FAILED;
    }

    GPtrArray *media = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_media_file_free);
    EntryWrites writes;
    entry_writes_init(&writes);
    gchar *error = NULL;

    for (guint i = 0; i < entry->patches->len && err == RH_OK; i++) {
        const gchar *display = g_ptr_array_index(entry->patches, i);
        GBytes *raw = g_ptr_array_index(entry->patches_raw, i);
        RhArchiveExtractOptions extract_options = {
            .target_dir = temp_dir,
            .entry = display
        };
        err = rh_archive_extract(archive, &extract_options, NULL);
        if (err != RH_OK) {
            error = g_strdup_printf("解压补丁 %s 失败：%s",
                                    display, rh_err_str(err));
            break;
        }

        gchar *src = g_build_filename(temp_dir, display, NULL);
        gchar *relative = patch_relative_path(display);
        gchar *dst = g_build_filename(options->root, game->dir_path, relative, NULL);
        gchar *parent = g_path_get_dirname(dst);
        ensure_dir(parent, &writes);
        g_free(parent);

        guint32 crc = 0;
        gint64 size = 0;
        err = copy_one(src, dst, &crc, &size, NULL, NULL, NULL, NULL, &error);
        g_free(src);
        if (err == RH_OK) {
            remember_file(&writes, dst);
            RhMediaFile *patch = rh_media_file_new();
            patch->kind = g_strdup("patcher");
            patch->filename = g_strdup(relative);
            patch->filename_raw = patch_relative_raw(raw);
            patch->has_size = TRUE;
            patch->size = size;
            patch->sort = (gint)i;
            g_ptr_array_add(media, patch);
        }
        g_free(relative);
        g_free(dst);
    }

    remove_tree(temp_dir);
    g_free(temp_dir);
    g_free(archive);

    if (err == RH_OK) {
        merge_patch_type(game, entry->patches);
        err = store_begin(store);
        if (err == RH_OK)
            err = store_game_append_media(store, game, media);
        if (err == RH_OK && options->job_id > 0) {
            gchar *outputs =
                import_written_names(options, game->dir_path, &writes);
            err = store_job_item_set(store, options->job_id, (int)seq,
                                     entry_label(entry), "import",
                                     entry->platform, game->id, "imported",
                                     outputs);
            g_free(outputs);
        }
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }

    if (err != RH_OK) {
        entry_writes_free(&writes, TRUE);
        if (error == NULL)
            error = g_strdup(rh_err_str(err));
        *out_message = error;
        g_ptr_array_free(media, TRUE);
        rh_game_free(game);
        return ENTRY_FAILED;
    }

    entry_writes_free(&writes, FALSE);
    g_ptr_array_free(media, TRUE);
    rh_game_free(game);
    *out_message = NULL;
    return ENTRY_IMPORTED;
}

/* 覆盖已有 ROM 时暂存的信息；backup_path 用于失败回滚。 */
typedef struct {
    gchar *game_id;
    gchar *filename;
    gint64 size;
    gchar *crc32;
    gchar *sha1;
    gchar *canon_sha1;
    gchar *canon_crc32;
    gint64 canon_size;
    gchar *new_path;
    gchar *backup_path;
} OverwriteItem;

static void overwrite_item_free(OverwriteItem *item)
{
    if (item == NULL)
        return;
    g_free(item->game_id);
    g_free(item->filename);
    g_free(item->crc32);
    g_free(item->sha1);
    g_free(item->canon_sha1);
    g_free(item->canon_crc32);
    g_free(item->new_path);
    g_free(item->backup_path);
    g_free(item);
}

/* 在同一目录内找一个不冲突的 "stem (n).ext"；找不到时退回原名。 */
static gchar *coexist_name(const gchar *dir, const gchar *filename)
{
    gchar *stem = rh_str_stem(filename);
    gchar *ext = rh_str_extension(filename);
    if (stem == NULL) {
        g_free(ext);
        return g_strdup(filename);
    }

    gchar *result = NULL;
    for (guint n = 2; n < 1000; n++) {
        gchar *candidate = ext != NULL
            ? g_strdup_printf("%s (%u)%s", stem, n, ext)
            : g_strdup_printf("%s (%u)", stem, n);
        gchar *full = g_build_filename(dir, candidate, NULL);
        gboolean exists = g_file_test(full, G_FILE_TEST_EXISTS);
        g_free(full);
        if (!exists) {
            result = candidate;
            break;
        }
        g_free(candidate);
    }
    g_free(stem);
    g_free(ext);
    return result != NULL ? result : g_strdup(filename);
}

/* 对带子目录的相对名（媒体/补丁）做改名共存，保留目录前缀。 */
static gchar *coexist_relative(const gchar *game_dir_abs, const gchar *relative)
{
    gchar *subdir = g_path_get_dirname(relative);
    gchar *base = g_path_get_basename(relative);
    gchar *sub_abs = g_build_filename(game_dir_abs, subdir, NULL);
    gchar *new_base = coexist_name(sub_abs, base);
    gchar *result = g_strcmp0(subdir, ".") == 0
        ? g_strdup(new_base)
        : g_build_filename(subdir, new_base, NULL);
    g_free(subdir);
    g_free(base);
    g_free(sub_abs);
    g_free(new_base);
    return result;
}

/* 附件落点的共存名：保持库里统一用 '/' 分隔。 */
static gchar *attachment_coexist(const gchar *game_dir_abs,
                                 const gchar *relative)
{
    gchar *subdir = g_path_get_dirname(relative);
    gchar *base = g_path_get_basename(relative);
    gchar *sub_abs = g_build_filename(game_dir_abs, subdir, NULL);
    gchar *new_base = coexist_name(sub_abs, base);
    gchar *result = g_strcmp0(subdir, ".") == 0
        ? g_strdup(new_base)
        : g_strconcat(subdir, "/", new_base, NULL);
    g_free(subdir);
    g_free(base);
    g_free(sub_abs);
    g_free(new_base);
    return result;
}

/* 媒体共存名用 "-1"、"-2" 而不是 "(2)"：媒体文件名要与 ROM 名对得上，
 * 括号编号会被前端当成另一个 ROM 名，媒体就找不到了。 */
static gchar *attachment_coexist_media(const gchar *game_dir_abs,
                                       const gchar *relative)
{
    gchar *subdir = g_path_get_dirname(relative);
    gchar *base = g_path_get_basename(relative);
    gchar *sub_abs = g_build_filename(game_dir_abs, subdir, NULL);
    gchar *stem = rh_str_stem(base);
    gchar *ext = rh_str_extension(base);
    gchar *new_base = NULL;

    if (stem != NULL) {
        for (guint n = 1; n < 1000; n++) {
            gchar *candidate = g_strdup_printf("%s-%u%s", stem, n,
                                                ext != NULL ? ext : "");
            gchar *full = g_build_filename(sub_abs, candidate, NULL);
            gboolean exists = g_file_test(full, G_FILE_TEST_EXISTS);
            g_free(full);
            if (!exists) {
                new_base = candidate;
                break;
            }
            g_free(candidate);
        }
    }
    if (new_base == NULL)
        new_base = g_strdup(base);

    gchar *result = g_strcmp0(subdir, ".") == 0
        ? g_strdup(new_base)
        : g_strconcat(subdir, "/", new_base, NULL);
    g_free(subdir);
    g_free(base);
    g_free(sub_abs);
    g_free(stem);
    g_free(ext);
    g_free(new_base);
    return result;
}

/*
 * 单独出现的补丁/媒体：落进已有游戏目录，或为空 ROM 的新条目建目录。
 * 目标目录已有同名文件时按 entry->collision_action 处理。
 */
static EntryOutcome execute_attachment(RhStore *store,
                                       const RhImportPlanEntry *entry,
                                       const RhImportExecOptions *options,
                                       guint seq, gchar **out_message)
{
    if (entry->attach_target == NULL || entry->roms->len != 1) {
        *out_message = g_strdup("附件条目缺少来源文件或落点");
        return ENTRY_SKIPPED;
    }
    if (entry->attach_duplicate) {
        *out_message = g_strdup("附件内容重复，已忽略");
        return ENTRY_SKIPPED;
    }

    RhErr err = RH_OK;
    RhGame *game = NULL;
    gboolean create_game = FALSE;

    if (entry->target_game_id != NULL) {
        game = store_game_get(store, entry->target_game_id, &err);
        if (err != RH_OK) {
            *out_message = g_strdup(rh_err_str(err));
            rh_game_free(game);
            return ENTRY_FAILED;
        }
        if (game == NULL) {
            *out_message = g_strdup("归属游戏不存在");
            return ENTRY_FAILED;
        }
    } else {
        if (entry->platform == NULL || entry->game_dir == NULL) {
            *out_message = g_strdup("平台未确定");
            return ENTRY_SKIPPED;
        }
        game = store_game_get_by_dir(store, entry->game_dir, &err);
        if (err != RH_OK) {
            *out_message = g_strdup(rh_err_str(err));
            rh_game_free(game);
            return ENTRY_FAILED;
        }
        if (game == NULL) {
            create_game = TRUE;
            game = rh_game_new();
            game->id = new_game_id(store);
            if (game->id == NULL) {
                rh_game_free(game);
                *out_message = g_strdup("无法生成游戏 ID");
                return ENTRY_FAILED;
            }
            game->platform = g_strdup(entry->platform);
            game->name = g_strdup(entry->name);
            game->game_main_name = g_strdup(entry->name);
            game->dir_path = g_strdup(entry->game_dir);
        }
    }

    const gchar *kind = entry->attach_kind == RH_ATTACH_PATCH
        ? "patcher" : entry->attach_media_kind;
    gchar *game_dir_abs = g_build_filename(options->root, game->dir_path, NULL);
    gchar *stored = g_strdup(entry->attach_target);
    gchar *dst = g_build_filename(game_dir_abs, stored, NULL);

    if (g_file_test(dst, G_FILE_TEST_EXISTS)) {
        /* 媒体一律自动改名共存（stem-1.ext），不走跳过/覆盖询问。 */
        if (entry->attach_kind == RH_ATTACH_MEDIA) {
            gchar *renamed = attachment_coexist_media(game_dir_abs, stored);
            g_free(stored);
            stored = renamed;
            g_free(dst);
            dst = g_build_filename(game_dir_abs, stored, NULL);
        } else if (entry->collision_action == RH_COLLISION_SKIP) {
            g_free(dst);
            g_free(stored);
            g_free(game_dir_abs);
            rh_game_free(game);
            *out_message = g_strdup("目标文件已存在");
            return ENTRY_SKIPPED;
        } else if (entry->collision_action == RH_COLLISION_COEXIST) {
            gchar *renamed = attachment_coexist(game_dir_abs, stored);
            g_free(stored);
            stored = renamed;
            g_free(dst);
            dst = g_build_filename(game_dir_abs, stored, NULL);
        } else {
            rh_trash_discard_file(store, options->root, game->dir_path,
                                  stored, kind);
            if (!create_game)
                store_delete_file_row_keep_game(store, game->id,
                                                stored, kind);
        }
    }

    gchar *src = source_path(options->source_dir, entry,
                             g_ptr_array_index(entry->roms_raw, 0));
    if (src == NULL) {
        g_free(dst);
        g_free(stored);
        g_free(game_dir_abs);
        rh_game_free(game);
        *out_message = g_strdup("来源文件名无法在当前平台定位");
        return ENTRY_FAILED;
    }

    EntryWrites writes;
    entry_writes_init(&writes);
    gchar *parent = g_path_get_dirname(dst);
    ensure_dir(parent, &writes);
    g_free(parent);

    guint32 crc = 0;
    gint64 size = 0;
    gchar *sha1 = NULL;
    gchar *error = NULL;
    err = copy_one(src, dst, &crc, &size, &sha1, NULL, NULL, NULL, &error);
    g_free(src);

    GPtrArray *media = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_media_file_free);
    if (err == RH_OK) {
        remember_file(&writes, dst);
        RhMediaFile *file = rh_media_file_new();
        file->kind = g_strdup(kind);
        file->filename = g_strdup(stored);
        file->has_size = TRUE;
        file->size = size;
        file->crc32 = g_strdup_printf("%08x", crc);
        file->sha1 = g_strdup(sha1);
        file->sort = 0;
        g_ptr_array_add(media, file);
    }
    g_free(sha1);

    if (err == RH_OK) {
        if (entry->attach_kind == RH_ATTACH_PATCH) {
            GPtrArray *names = g_ptr_array_new();
            g_ptr_array_add(names, (gpointer)entry->attach_target);
            merge_patch_type(game, names);
            g_ptr_array_free(names, TRUE);
        }
        err = store_begin(store);
        if (err == RH_OK) {
            if (create_game) {
                GPtrArray *no_roms = g_ptr_array_new();
                err = store_game_insert(store, game, no_roms, media, NULL);
                g_ptr_array_free(no_roms, TRUE);
            } else {
                err = store_game_append_media(store, game, media);
            }
        }
        if (err == RH_OK && options->job_id > 0) {
            gchar *outputs =
                import_written_names(options, game->dir_path, &writes);
            err = store_job_item_set(store, options->job_id, (int)seq,
                                     entry_label(entry), "import",
                                     entry->platform, game->id, "imported",
                                     outputs);
            g_free(outputs);
        }
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }

    g_ptr_array_free(media, TRUE);
    g_free(dst);
    g_free(stored);
    g_free(game_dir_abs);

    if (err != RH_OK) {
        entry_writes_free(&writes, TRUE);
        if (error == NULL)
            error = g_strdup(rh_err_str(err));
        *out_message = error;
        rh_game_free(game);
        return ENTRY_FAILED;
    }

    entry_writes_free(&writes, FALSE);
    rh_game_free(game);
    *out_message = NULL;
    return ENTRY_IMPORTED;
}

void rh_import_plan_detect_collisions(RhImportPlan *plan, const char *root)
{
    if (plan == NULL || root == NULL)
        return;

    for (guint e = 0; e < plan->entries->len; e++) {
        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, e);
        if (entry->collisions == NULL)
            entry->collisions = g_ptr_array_new_with_free_func(g_free);
        else
            g_ptr_array_set_size(entry->collisions, 0);

        if (entry->game_dir == NULL)
            continue;

        /* 内容重复的附件整条跳过，不再作为同名冲突二次询问：
         * 否则确认框会一边说“重复已忽略”，一边又列它为目标目录冲突。 */
        if (entry->attach_duplicate)
            continue;
        gchar *dir = g_build_filename(root, entry->game_dir, NULL);

        /* 附件只有唯一落点（patcher/ 或媒体目录），不按 ROM 规则探测。 */
        if (entry->attach_kind != RH_ATTACH_NONE) {
            if (entry->attach_target != NULL) {
                gchar *full =
                    g_build_filename(dir, entry->attach_target, NULL);
                if (g_file_test(full, G_FILE_TEST_EXISTS)) {
                    if (entry->attach_kind == RH_ATTACH_MEDIA) {
                        /* 媒体没有 DAT 名，同名不同内容一律自动改名共存
                         * （stem-1.ext），不要弹冲突框打断用户。 */
                        entry->collision_action = RH_COLLISION_COEXIST;
                    } else {
                        g_ptr_array_add(entry->collisions,
                                        g_strdup(entry->attach_target));
                    }
                }
                g_free(full);
            }
            g_free(dir);
            continue;
        }

        for (guint i = 0; i < entry->roms->len; i++) {
            /* 已在查重对话框里由用户处置过的 ROM 不再算冲突：忽略的不会写入，
             * 覆盖/共存的落点由查重结果决定，重复询问只会让用户困惑。 */
            if (find_dup(entry, i) != NULL)
                continue;
            /* ROM 相对路径可能带来源目录前缀，落盘只看文件名 */
            const gchar *name = rh_str_basename(
                g_ptr_array_index(entry->roms, i));
            gchar *full = g_build_filename(dir, name, NULL);
            if (g_file_test(full, G_FILE_TEST_EXISTS))
                g_ptr_array_add(entry->collisions, g_strdup(name));
            g_free(full);
        }
        /* 目录内媒体同样自动改名共存，不列入冲突询问：媒体名由 ROM 名
         * 推导，换封面重导时不该每次都弹框。 */
        for (guint i = 0; i < entry->patches->len; i++) {
            gchar *relative =
                patch_relative_path(g_ptr_array_index(entry->patches, i));
            gchar *full = g_build_filename(dir, relative, NULL);
            if (g_file_test(full, G_FILE_TEST_EXISTS))
                g_ptr_array_add(entry->collisions, g_strdup(relative));
            g_free(full);
            g_free(relative);
        }
        g_free(dir);
    }
}

/* 条目执行时的目标游戏分组：内容重复的 ROM 可能被归入已有游戏，而其余
 * ROM 仍进入条目自己的游戏目录，因此一个条目可能写入多个游戏。 */
typedef struct {
    gchar     *game_dir;   /* 相对库根 */
    RhGame    *game;       /* 已有或新建，由本结构持有 */
    gboolean   existing;   /* 写入前库里是否已有该游戏 */
    gboolean   is_own;     /* 是否条目自己的游戏目录 */
    GPtrArray *roms;       /* RhRomFile* */
    GPtrArray *media;      /* RhMediaFile* */
} DestGroup;

static void dest_group_free(gpointer data)
{
    DestGroup *group = data;
    if (group == NULL)
        return;
    g_free(group->game_dir);
    rh_game_free(group->game);
    if (group->roms != NULL)
        g_ptr_array_free(group->roms, TRUE);
    if (group->media != NULL)
        g_ptr_array_free(group->media, TRUE);
    g_free(group);
}

static DestGroup *dest_group_find(GPtrArray *groups, const gchar *game_dir)
{
    for (guint i = 0; i < groups->len; i++) {
        DestGroup *group = g_ptr_array_index(groups, i);
        if (g_strcmp0(group->game_dir, game_dir) == 0)
            return group;
    }
    return NULL;
}

/* 「作为独立游戏」时，条目原目录已被占用就分配 "<name> (2)" 之类的新目录，
 * 并同步给游戏显示名加同样的后缀，避免主界面出现两个同名条目。
 * out_name 可为 NULL；非 NULL 时返回新分配的游戏显示名。 */
static gchar *unique_independent_dir(RhStore *store, const char *root,
                                     const RhImportPlanEntry *entry,
                                     gchar **out_name)
{
    if (out_name != NULL)
        *out_name = NULL;
    const gchar *base_name = entry->name != NULL ? entry->name : "";
    gchar *safe = rh_str_sanitize_component(base_name);
    for (guint n = 1; n < 1000; n++) {
        gchar *candidate = n == 1
            ? g_strconcat(entry->platform, "/", safe, NULL)
            : g_strdup_printf("%s/%s (%u)", entry->platform, safe, n);
        RhErr err = RH_OK;
        RhGame *existing = store_game_get_by_dir(store, candidate, &err);
        if (existing != NULL)
            rh_game_free(existing);
        if (err != RH_OK) {
            g_free(candidate);
            break;
        }
        gchar *abs = g_build_filename(root, candidate, NULL);
        gboolean occupied = g_file_test(abs, G_FILE_TEST_EXISTS);
        g_free(abs);
        if (!occupied) {
            if (out_name != NULL) {
                *out_name = n == 1
                    ? g_strdup(base_name)
                    : g_strdup_printf("%s (%u)", base_name, n);
            }
            g_free(safe);
            return candidate;
        }
        g_free(candidate);
    }
    g_free(safe);
    return g_strdup(entry->game_dir);
}

static DestGroup *dest_group_get(GPtrArray *groups, RhStore *store,
                                 const RhImportPlanEntry *entry,
                                 const gchar *game_dir, gboolean is_own,
                                 gboolean multi_disc, const gchar *fallback_name,
                                 RhErr *out_err, gchar **out_error)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    DestGroup *found = dest_group_find(groups, game_dir);
    if (found != NULL)
        return found;

    RhErr err = RH_OK;
    RhGame *game = store_game_get_by_dir(store, game_dir, &err);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        if (out_error != NULL && *out_error == NULL)
            *out_error = g_strdup(rh_err_str(err));
        return NULL;
    }
    gboolean existing = game != NULL;
    if (game == NULL) {
        game = rh_game_new();
        game->id = new_game_id(store);
        if (game->id == NULL) {
            rh_game_free(game);
            if (out_err != NULL)
                *out_err = RH_ERR_DB;
            if (out_error != NULL && *out_error == NULL)
                *out_error = g_strdup("无法生成游戏 ID");
            return NULL;
        }
        const gchar *display_name = entry->name != NULL ? entry->name : "";
        if (fallback_name != NULL && fallback_name[0] != '\0')
            display_name = fallback_name;
        game->platform = g_strdup(entry->platform);
        game->name = g_strdup(display_name);
        game->game_main_name = g_strdup(display_name);
        game->dir_path = g_strdup(game_dir);
        game->is_multi_disc = is_own ? multi_disc : FALSE;
        game->is_arcade = is_own ? entry->is_arcade : FALSE;
        if (entry->rom_format != NULL) {
            g_free(game->rom_format);
            game->rom_format = g_strdup(entry->rom_format);
        }
        g_free(game->patch_type);
        game->patch_type = is_own ? patch_type_for(entry->patches)
                                  : g_strdup("");
    }

    DestGroup *group = g_new0(DestGroup, 1);
    group->game_dir = g_strdup(game_dir);
    group->game = game;
    group->existing = existing;
    group->is_own = is_own;
    group->roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    group->media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    g_ptr_array_add(groups, group);
    return group;
}

static EntryOutcome execute_entry(RhStore *store, const RhPlatformRules *rules,
                                  const RhImportPlanEntry *entry,
                                  const RhImportExecOptions *options,
                                  guint seq, guint *out_renamed,
                                  RhImportExecStats *stats,
                                  gchar **out_message)
{
    if (out_renamed != NULL)
        *out_renamed = 0;

    if (entry->attach_kind != RH_ATTACH_NONE)
        return execute_attachment(store, entry, options, seq, out_message);

    if (entry->is_patch_bundle)
        return execute_patch_bundle(store, entry, options, seq, out_message);

    if (entry->needs_attach_decision) {
        /* 交互阶段没判定的条目不猜：宁可跳过，也不把补丁当游戏导进去。 */
        *out_message = g_strdup("未判定是游戏还是补丁/媒体");
        return ENTRY_SKIPPED;
    }

    if (entry->platform == NULL || entry->game_dir == NULL) {
        *out_message = g_strdup("平台未确定");
        return ENTRY_SKIPPED;
    }
    if (entry->roms->len == 0) {
        *out_message = g_strdup("没有可导入的 ROM");
        return ENTRY_SKIPPED;
    }

    /* 多碟整套选择「跳过」：已命中的和未命中的碟都不导入。 */
    if (entry->dup_set_skip) {
        if (stats != NULL)
            stats->dup_ignored += entry->dups != NULL ? entry->dups->len : 0;
        *out_message = g_strdup("多碟游戏重复，已跳过");
        return ENTRY_SKIPPED;
    }

    const gboolean fill_mode = entry->dup_set_fill;
    const gchar *fill_dir = entry->dup_set_target_game_dir;

    guint ignored_count = 0;
    for (guint i = 0; i < entry->roms->len; i++) {
        const RhImportDup *dup = find_dup(entry, i);
        if (dup != NULL && dup->action == RH_DUP_IGNORE)
            ignored_count++;
    }
    if (ignored_count == entry->roms->len &&
        entry->media->len == 0 && entry->patches->len == 0) {
        if (stats != NULL)
            stats->dup_ignored += ignored_count;
        *out_message = g_strdup("重复 ROM 已忽略");
        return ENTRY_SKIPPED;
    }

    /* 碟号识别：至少两个不同碟号才算多碟，避免把 cue/bin 误判成多碟。 */
    gboolean disc_seen[100] = {FALSE};
    gint disc_count = 0;
    gint max_disc = 0;
    for (guint i = 0; i < entry->roms->len; i++) {
        int disc = 0;
        if (rh_str_parse_disc(g_ptr_array_index(entry->roms, i), &disc) &&
            disc > 0 && disc < 100) {
            if (!disc_seen[disc]) {
                disc_seen[disc] = TRUE;
                disc_count++;
            }
            if (disc > max_disc)
                max_disc = disc;
        }
    }
    gboolean multi_disc = disc_count >= 2;
    gchar *m3u_name = NULL;
    if (multi_disc && options->generate_m3u)
        m3u_name = m3u_name_for(entry);

    /* 有「作为独立游戏」的处置时，确保条目使用未被占用的游戏目录；
     * 否则重导同目录会因 dir_path 相同而被并入已有游戏。 */
    gboolean has_separate = FALSE;
    if (entry->dups != NULL) {
        for (guint i = 0; i < entry->dups->len; i++) {
            const RhImportDup *dup = g_ptr_array_index(entry->dups, i);
            if (dup->action == RH_DUP_SEPARATE) {
                has_separate = TRUE;
                break;
            }
        }
    }
    gchar *own_name = NULL;
    gchar *own_dir = has_separate
        ? unique_independent_dir(store, options->root, entry, &own_name)
        : g_strdup(entry->game_dir);

    /* 冲突处理：用户选择“跳过”时，只要目标存在就整条跳过；选择“覆盖/共存”
     * 时在下面写入循环里逐文件处理（覆盖的旧文件进库内回收库）。 */
    if (entry->collision_action == RH_COLLISION_SKIP) {
        for (guint i = 0; i < entry->roms->len; i++) {
            if (find_dup(entry, i) != NULL)
                continue;
            gchar *dst = target_path(options, own_dir,
                                     rh_str_basename(g_ptr_array_index(
                                         entry->roms, i)));
            gboolean exists = g_file_test(dst, G_FILE_TEST_EXISTS);
            g_free(dst);
            if (exists) {
                g_free(m3u_name);
                g_free(own_name);
                g_free(own_dir);
                *out_message = g_strdup("目标文件已存在");
                return ENTRY_SKIPPED;
            }
        }
        /* 媒体不参与冲突询问：同名不同内容会在写入时自动改名共存。 */
        for (guint i = 0; i < entry->patches->len; i++) {
            gchar *relative =
                patch_relative_path(g_ptr_array_index(entry->patches, i));
            gchar *dst = target_path(options, own_dir, relative);
            g_free(relative);
            gboolean exists = g_file_test(dst, G_FILE_TEST_EXISTS);
            g_free(dst);
            if (exists) {
                g_free(m3u_name);
                g_free(own_name);
                g_free(own_dir);
                *out_message = g_strdup("目标补丁文件已存在");
                return ENTRY_SKIPPED;
            }
        }
        /* m3u 是生成物：目标已存在时直接重写，不算冲突，更不能因此整条跳过。 */
    }

    GPtrArray *groups = g_ptr_array_new_with_free_func(dest_group_free);
    GPtrArray *overwrites = g_ptr_array_new_with_free_func(
        (GDestroyNotify)overwrite_item_free);
    EntryWrites writes;
    entry_writes_init(&writes);
    gboolean coexisted_any = FALSE;
    RhErr err = RH_OK;
    gchar *error = NULL;

    for (guint i = 0; i < entry->roms->len && err == RH_OK; i++) {
        const gchar *display = rh_str_basename(
            g_ptr_array_index(entry->roms, i));
        GBytes *raw = i < entry->roms_raw->len
            ? g_ptr_array_index(entry->roms_raw, i) : NULL;
        const RhImportDup *dup = find_dup(entry, i);
        if (dup != NULL && dup->action == RH_DUP_IGNORE) {
            if (stats != NULL)
                stats->dup_ignored++;
            continue;
        }
        gboolean overwrite = dup != NULL && dup->action == RH_DUP_OVERWRITE;
        /* 多碟部分重复「补全」：未命中的碟按归入已有游戏处理，
         * 已命中的碟上面已按 IGNORE 跳过，不重复添加。 */
        gboolean fill_merge = fill_mode && dup == NULL &&
            fill_dir != NULL && fill_dir[0] != '\0';
        gboolean merge = (dup != NULL && dup->action == RH_DUP_MERGE) ||
                         fill_merge;

        gchar *derived_dir = NULL;
        const gchar *dest_dir = own_dir;
        if (merge || overwrite) {
            if (fill_merge) {
                dest_dir = fill_dir;
            } else {
                dest_dir = dup->existing_game_dir;
                if ((dest_dir == NULL || dest_dir[0] == '\0') &&
                    dup->existing_rel_path != NULL) {
                    derived_dir = g_path_get_dirname(dup->existing_rel_path);
                    dest_dir = derived_dir;
                }
            }
            if (dest_dir == NULL || dest_dir[0] == '\0') {
                err = RH_ERR_INVALID;
                error = g_strdup("覆盖或归入目标路径无效");
                g_free(derived_dir);
                break;
            }
        }
        const gchar *fallback_name = NULL;
        if (fill_merge)
            fallback_name = entry->dup_set_target_game_name;
        else if (merge || overwrite)
            fallback_name = dup != NULL ? dup->existing_name : NULL;
        else if (g_strcmp0(dest_dir, own_dir) == 0 && own_name != NULL)
            fallback_name = own_name;
        gboolean dest_is_own = g_strcmp0(dest_dir, own_dir) == 0;
        DestGroup *group = dest_group_get(
            groups, store, entry, dest_dir, dest_is_own, multi_disc,
            fallback_name, &err, &error);
        g_free(derived_dir);
        if (group == NULL) {
            if (err == RH_OK)
                err = RH_ERR_DB;
            break;
        }

        gboolean plain_overwrite = FALSE;
        gboolean coexist = FALSE;
        if (dup == NULL && !fill_merge &&
            entry->collision_action != RH_COLLISION_SKIP) {
            gchar *probe = target_path(options, own_dir, display);
            if (g_file_test(probe, G_FILE_TEST_EXISTS)) {
                if (entry->collision_action == RH_COLLISION_COEXIST)
                    coexist = TRUE;
                else
                    plain_overwrite = TRUE;
            }
            g_free(probe);
        }

        gchar *src = source_path(options->source_dir, entry, raw);
        if (src == NULL) {
            err = RH_ERR_INVALID;
            error = g_strdup("来源文件名无法在当前平台定位");
            break;
        }

        gchar *dst = NULL;
        gchar *stored_name = NULL;
        if (overwrite) {
            dst = g_build_filename(options->root, dup->existing_rel_path, NULL);
            stored_name = g_strdup(dup->existing_filename);
            if (dst == NULL || stored_name == NULL) {
                err = RH_ERR_INVALID;
                error = g_strdup("覆盖目标路径无效");
                g_free(src);
                g_free(dst);
                g_free(stored_name);
                break;
            }
            /* 被替换的旧文件先进回收库（保留记录行，稍后用新哈希更新），
             * 而不是直接丢掉。 */
            gchar *dup_dir = g_path_get_dirname(dup->existing_rel_path);
            rh_trash_discard_file(store, options->root, dup_dir,
                                  dup->existing_filename, NULL);
            g_free(dup_dir);
        } else {
            if (merge) {
                /* 归入已有游戏：目录里没有同名就保持源文件名；确有同名才
                 * 用 " (2)" 后缀共存，不因不同目录/不同文件名自动改名。 */
                gchar *dir_abs = g_build_filename(options->root, dest_dir, NULL);
                gchar *probe = g_build_filename(dir_abs, display, NULL);
                if (g_file_test(probe, G_FILE_TEST_EXISTS)) {
                    coexist = TRUE;
                    stored_name = coexist_name(dir_abs, display);
                } else {
                    stored_name = g_strdup(display);
                }
                g_free(probe);
                g_free(dir_abs);
            } else if (coexist) {
                gchar *dir_abs = g_build_filename(options->root, dest_dir, NULL);
                stored_name = coexist_name(dir_abs, display);
                g_free(dir_abs);
            } else {
                stored_name = g_strdup(display);
            }
            dst = target_path(options, dest_dir, stored_name);
        }

        if (plain_overwrite) {
            /* 旧文件进库内回收库，旧记录行先删掉（不清理空游戏）。 */
            rh_trash_discard_file(store, options->root, dest_dir, display,
                                  NULL);
            if (group->existing)
                store_delete_file_row_keep_game(store, group->game->id, display,
                                                NULL);
        }

        gchar *parent = g_path_get_dirname(dst);
        ensure_dir(parent, &writes);
        g_free(parent);

        guint32 crc = 0;
        gint64 size = 0;
        guint32 canon_crc = 0;
        gint64 canon_size = 0;
        gchar *sha1 = NULL;
        gchar *canon = NULL;
        err = copy_one(src, dst, &crc, &size, &sha1, &canon, &canon_crc,
                       &canon_size, &error);
        g_free(src);
        if (err != RH_OK) {
            g_free(stored_name);
            g_free(dst);
            g_free(sha1);
            g_free(canon);
            break;
        }

        /* 压缩包：DAT 比对的是包内 ROM，不是整包。单 ROM 包取包内摘要作为
         * 内容摘要，多文件包保持整包摘要（不做 DAT 比对）。 */
        gboolean archive_rom = name_is_archive(rules, stored_name);
        if (archive_rom) {
            gchar *inner = archive_single_rom_entry(rules, dst);
            if (inner != NULL) {
                guint32 inner_crc = 0;
                gint64 inner_size = 0;
                gchar *inner_sha1 = NULL;
                if (rh_archive_hash_entry(dst, inner, &inner_crc, &inner_sha1,
                                          &inner_size) == RH_OK) {
                    g_free(canon);
                    canon = g_strdup(inner_sha1);
                    canon_crc = inner_crc;
                    canon_size = inner_size;
                }
                g_free(inner_sha1);
                g_free(inner);
            }
        }

        if (overwrite) {
            OverwriteItem *item = g_new0(OverwriteItem, 1);
            item->game_id = g_strdup(dup->existing_game_id != NULL
                                         ? dup->existing_game_id
                                         : group->game->id);
            item->filename = g_strdup(dup->existing_filename);
            item->size = size;
            item->crc32 = g_strdup_printf("%08x", crc);
            item->sha1 = g_strdup(sha1);
            item->canon_sha1 = g_strdup(canon);
            item->canon_crc32 = g_strdup_printf("%08x", canon_crc);
            item->canon_size = canon_size;
            item->new_path = g_strdup(dst);
            item->backup_path = NULL;
            g_ptr_array_add(overwrites, item);
            if (stats != NULL)
                stats->dup_overwritten++;
            remember_mapping(&writes, display, dst);
            g_free(stored_name);
            g_free(dst);
            g_free(sha1);
            g_free(canon);
            continue;
        }

        if (coexist) {
            coexisted_any = TRUE;
            if (stats != NULL)
                stats->dup_coexisted++;
        } else if (merge) {
            if (stats != NULL)
                stats->dup_merged++;
        }
        remember_file(&writes, dst);
        gchar *final_dst = g_strdup(dst);

        RhRomFile *rom = rh_rom_file_new();
        rom->filename = g_strdup(stored_name);
        if (!coexist)
            rom->filename_raw = g_bytes_ref(raw);
        rom->has_size = TRUE;
        rom->size = size;
        rom->crc32 = g_strdup_printf("%08x", crc);
        rom->sha1 = g_strdup(sha1);
        rom->canon_sha1 = g_strdup(canon);
        rom->canon_crc32 = g_strdup_printf("%08x", canon_crc);
        rom->canon_size = canon_size;
        rom->sort = (gint)i;
        int disc = 0;
        if (rh_str_parse_disc(stored_name, &disc) && disc > 0 && disc < 100)
            rom->disc_no = disc;
        if (options->match_dat)
            match_rom(store, entry, rom, group->game,
                      crc, sha1, size, canon_crc, canon,
                      canon_size > 0 ? canon_size : size);

        /* 命名策略：命中 DAT 且要求标准名时，在同一游戏目录内改名。
         * 目标已存在或改名失败就保留来源名，绝不覆盖其他文件。
         * 共存已经改过名，不再叠加 DAT 改名。
         *
         * 统一规则：只取 DAT 标准名的「主干」，后缀沿用来源文件自己的。
         * DAT 里的 rom name 描述的是包内文件（如 xxx.nes），若直接拿它改名，
         * 压缩包会变成「内容是 zip、名字是 .nes」；裸文件后缀也可能被改成别的
         * 格式（.unf/.nes 互换），都会让播放器/导出认错。 */
        if (!coexist && options->name_mode == RH_IMPORT_NAMES_DAT &&
            rom->dat_name != NULL && rom->dat_name[0] != '\0') {
            gchar *container = rh_str_extension(stored_name);
            gchar *stem = rh_str_stem(rom->dat_name);
            gchar *want = NULL;
            if (container != NULL && stem != NULL && stem[0] != '\0')
                want = g_strconcat(stem, container, NULL);
            else
                want = g_strdup(rom->dat_name);
            g_free(container);
            g_free(stem);

            if (want != NULL && g_strcmp0(want, rom->filename) != 0) {
                gchar *safe = rh_str_sanitize_component(want);
                if (safe != NULL && safe[0] != '\0' &&
                    strchr(safe, '/') == NULL && strchr(safe, '\\') == NULL) {
                    gchar *renamed_dst = target_path(options, dest_dir, safe);
                    if (g_strcmp0(renamed_dst, dst) != 0 &&
                        !g_file_test(renamed_dst, G_FILE_TEST_EXISTS) &&
                        g_rename(dst, renamed_dst) == 0) {
                        remember_file(&writes, renamed_dst);
                        g_free(final_dst);
                        final_dst = g_strdup(renamed_dst);
                        g_free(rom->filename);
                        rom->filename = safe;
                        safe = NULL;
                        if (rom->filename_raw != NULL) {
                            g_bytes_unref(rom->filename_raw);
                            rom->filename_raw = NULL;
                        }
                        if (out_renamed != NULL)
                            (*out_renamed)++;
                    }
                    g_free(renamed_dst);
                }
                g_free(safe);
            }
            g_free(want);
        }

        /* 记录源名 → 最终入库名（含 DAT 改名与共存编号），结果详情按行展示。 */
        remember_mapping(&writes, display, final_dst);
        g_free(final_dst);
        g_ptr_array_add(group->roms, rom);
        g_free(stored_name);
        g_free(dst);
        g_free(sha1);
        g_free(canon);
    }

    DestGroup *own_group = NULL;
    for (guint gi = 0; gi < groups->len; gi++) {
        DestGroup *group = g_ptr_array_index(groups, gi);
        if (group->is_own) {
            own_group = group;
            break;
        }
    }
    DestGroup *attach_group = own_group;
    if (attach_group == NULL && groups->len > 0)
        attach_group = g_ptr_array_index(groups, 0);
    if (err == RH_OK && attach_group == NULL &&
        (entry->media->len > 0 || entry->patches->len > 0)) {
        attach_group = dest_group_get(groups, store, entry, own_dir, TRUE,
                                      multi_disc, NULL, &err, &error);
    }
    const gchar *attach_dir = attach_group != NULL ? attach_group->game_dir
                                                   : own_dir;

    for (guint i = 0; i < entry->media->len && err == RH_OK; i++) {
        RhImportMediaFile *m = g_ptr_array_index(entry->media, i);
        gchar *src = source_path(options->source_dir, entry, m->filename_raw);
        if (src == NULL) {
            err = RH_ERR_INVALID;
            error = g_strdup("来源媒体文件名无法定位");
            break;
        }

        gchar *game_dir_abs =
            g_build_filename(options->root, attach_dir, NULL);
        gchar *stored = g_strdup(m->filename);
        gchar *probe = target_path(options, attach_dir, m->filename);
        gboolean exists = g_file_test(probe, G_FILE_TEST_EXISTS);
        if (exists) {
            /* 媒体同名时自动改名共存（stem-1.ext），不覆盖、不跳过。 */
            g_free(stored);
            stored = attachment_coexist_media(game_dir_abs, m->filename);
        }
        g_free(probe);
        g_free(game_dir_abs);

        gchar *dst = target_path(options, attach_dir, stored);
        gchar *parent = g_path_get_dirname(dst);
        ensure_dir(parent, &writes);
        g_free(parent);

        guint32 crc = 0;
        gint64 size = 0;
        gchar *sha1 = NULL;
        err = copy_one(src, dst, &crc, &size, &sha1, NULL, NULL, NULL, &error);
        g_free(src);
        if (err == RH_OK) {
            remember_file(&writes, dst);
            remember_mapping(&writes, m->filename, dst);
            RhMediaFile *media_file = rh_media_file_new();
            media_file->kind = g_strdup(m->kind);
            media_file->filename = g_strdup(stored);
            media_file->filename_raw =
                g_strcmp0(stored, m->filename) == 0 && m->filename_raw != NULL
                    ? g_bytes_ref(m->filename_raw) : NULL;
            media_file->has_size = TRUE;
            media_file->size = size;
            media_file->crc32 = g_strdup_printf("%08x", crc);
            media_file->sha1 = g_strdup(sha1);
            media_file->sort = (gint)i;
            g_ptr_array_add(attach_group->media, media_file);
        }
        g_free(sha1);
        g_free(dst);
        g_free(stored);
    }

    for (guint i = 0; i < entry->patches->len && err == RH_OK; i++) {
        const gchar *display = g_ptr_array_index(entry->patches, i);
        GBytes *raw = g_ptr_array_index(entry->patches_raw, i);
        gchar *src = source_path(options->source_dir, entry, raw);
        if (src == NULL) {
            err = RH_ERR_INVALID;
            error = g_strdup("来源补丁文件名无法定位");
            break;
        }
        gchar *relative = patch_relative_path(display);
        gchar *stored = g_strdup(relative);
        gchar *probe = target_path(options, attach_dir, relative);
        gboolean exists = g_file_test(probe, G_FILE_TEST_EXISTS);
        if (exists && entry->collision_action == RH_COLLISION_COEXIST) {
            gchar *game_dir_abs =
                g_build_filename(options->root, attach_dir, NULL);
            g_free(stored);
            stored = coexist_relative(game_dir_abs, relative);
            g_free(game_dir_abs);
        } else if (exists &&
                   entry->collision_action == RH_COLLISION_OVERWRITE) {
            rh_trash_discard_file(store, options->root, attach_dir, relative,
                                  "patcher");
            if (attach_group->existing)
                store_delete_file_row_keep_game(store, attach_group->game->id,
                                                relative, "patcher");
        }
        g_free(probe);

        gchar *dst = target_path(options, attach_dir, stored);
        gchar *parent = g_path_get_dirname(dst);
        ensure_dir(parent, &writes);
        g_free(parent);

        guint32 crc = 0;
        gint64 size = 0;
        gchar *sha1 = NULL;
        err = copy_one(src, dst, &crc, &size, &sha1, NULL, NULL, NULL, &error);
        g_free(src);
        if (err == RH_OK) {
            remember_file(&writes, dst);
            remember_mapping(&writes, display, dst);
            RhMediaFile *patch = rh_media_file_new();
            patch->kind = g_strdup("patcher");
            patch->filename = g_strdup(stored);
            patch->filename_raw = g_strcmp0(stored, relative) == 0
                ? patch_relative_raw(raw) : NULL;
            patch->has_size = TRUE;
            patch->size = size;
            patch->crc32 = g_strdup_printf("%08x", crc);
            patch->sha1 = g_strdup(sha1);
            patch->sort = (gint)i;
            g_ptr_array_add(attach_group->media, patch);
        }
        g_free(sha1);
        g_free(stored);
        g_free(relative);
        g_free(dst);
    }

    /* 多碟：按碟号顺序生成 m3u。
     * 归入/补全已有游戏时，把已有游戏的 ROM 与新加入的 ROM 合并重写
     * 该游戏原有的 m3u（保留文件名、不另生成 "(2).m3u"），使播放列表
     * 始终包含该游戏的全部碟；独立新游戏则生成自己的 m3u。 */
    if (err == RH_OK && m3u_name != NULL && attach_group != NULL) {
        GPtrArray *db_roms = NULL;
        if (attach_group->existing && attach_group->game != NULL &&
            attach_group->game->id != NULL) {
            RhErr rom_err = RH_OK;
            db_roms = store_roms_for_game(store, attach_group->game->id,
                                          &rom_err);
            if (rom_err != RH_OK) {
                err = rom_err;
                error = g_strdup(rh_err_str(rom_err));
                if (db_roms != NULL)
                    g_ptr_array_unref(db_roms);
                db_roms = NULL;
            }
        }
        if (err == RH_OK) {
            gint max_out_disc = max_disc;
            if (db_roms != NULL) {
                for (guint i = 0; i < db_roms->len; i++) {
                    RhRomFile *rom = g_ptr_array_index(db_roms, i);
                    if (rom->disc_no > max_out_disc)
                        max_out_disc = rom->disc_no;
                }
            }
            for (guint i = 0; i < attach_group->roms->len; i++) {
                RhRomFile *rom = g_ptr_array_index(attach_group->roms, i);
                if (rom->disc_no > max_out_disc)
                    max_out_disc = rom->disc_no;
            }

            GString *playlist = g_string_new(NULL);
            for (gint disc = 1; disc <= max_out_disc; disc++) {
                if (db_roms != NULL) {
                    for (guint i = 0; i < db_roms->len; i++) {
                        RhRomFile *rom = g_ptr_array_index(db_roms, i);
                        if (rom->disc_no == disc)
                            g_string_append_printf(playlist, "%s\n",
                                                   rom->filename);
                    }
                }
                for (guint i = 0; i < attach_group->roms->len; i++) {
                    RhRomFile *rom = g_ptr_array_index(attach_group->roms, i);
                    if (rom->disc_no == disc)
                        g_string_append_printf(playlist, "%s\n",
                                               rom->filename);
                }
            }

            gchar *playlist_name = NULL;
            if (attach_group->existing) {
                const gchar *base_name =
                    attach_group->game != NULL &&
                    attach_group->game->name != NULL &&
                    attach_group->game->name[0] != '\0'
                        ? attach_group->game->name
                        : (entry->name != NULL ? entry->name : "game");
                gchar *safe = rh_str_sanitize_component(base_name);
                playlist_name = g_strconcat(safe, ".m3u", NULL);
                g_free(safe);
            } else {
                playlist_name = g_strdup(m3u_name);
                gchar *m3u_probe = target_path(options, attach_dir, m3u_name);
                if (g_file_test(m3u_probe, G_FILE_TEST_EXISTS)) {
                    if (coexisted_any ||
                        entry->collision_action == RH_COLLISION_COEXIST) {
                        gchar *game_dir_abs =
                            g_build_filename(options->root, attach_dir, NULL);
                        g_free(playlist_name);
                        playlist_name = coexist_relative(game_dir_abs, m3u_name);
                        g_free(game_dir_abs);
                    } else if (entry->collision_action ==
                               RH_COLLISION_OVERWRITE) {
                        rh_trash_discard_file(store, options->root, attach_dir,
                                              m3u_name, NULL);
                    }
                }
                g_free(m3u_probe);
            }

            gchar *dst = target_path(options, attach_dir, playlist_name);
            err = write_text_atomic(dst, playlist->str, &error);
            if (err == RH_OK) {
                remember_file(&writes, dst);
                remember_mapping(&writes, NULL, dst);
            }
            g_free(dst);
            g_free(playlist_name);
            g_string_free(playlist, TRUE);
        }
        if (db_roms != NULL)
            g_ptr_array_unref(db_roms);
    }
    g_free(m3u_name);

    if (err == RH_OK) {
        err = store_begin(store);
        for (guint i = 0; err == RH_OK && i < overwrites->len; i++) {
            OverwriteItem *item = g_ptr_array_index(overwrites, i);
            err = store_rom_set_hashes(store, item->game_id, item->filename,
                                       item->size, item->crc32, item->sha1,
                                       item->canon_sha1, item->canon_crc32,
                                       item->canon_size);
        }
        for (guint gi = 0; err == RH_OK && gi < groups->len; gi++) {
            DestGroup *group = g_ptr_array_index(groups, gi);
            if (group->roms->len == 0 && group->media->len == 0)
                continue;
            if (group->existing) {
                if (group->roms->len > 0)
                    err = store_game_append_roms(store, group->game->id,
                                                 group->roms, group->media);
                else
                    err = store_game_append_media(store, group->game,
                                                  group->media);
            } else {
                merge_patch_type(group->game, entry->patches);
                err = store_game_insert(store, group->game, group->roms,
                                        group->media, NULL);
            }
        }
        if (err == RH_OK && options->job_id > 0) {
            DestGroup *primary = own_group;
            if (primary == NULL && groups->len > 0)
                primary = g_ptr_array_index(groups, 0);
            const char *job_target = primary != NULL && primary->game != NULL
                ? primary->game->id : NULL;
            if (job_target == NULL && overwrites->len > 0)
                job_target = ((OverwriteItem *)g_ptr_array_index(
                    overwrites, 0))->game_id;
            gchar *outputs = import_written_names(
                options, primary != NULL ? primary->game_dir
                                         : entry->game_dir,
                &writes);
            err = store_job_item_set(store, options->job_id, (int)seq,
                                     entry_label(entry), "import",
                                     entry->platform, job_target, "imported",
                                     outputs);
            g_free(outputs);
        }
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }

    if (err != RH_OK) {
        entry_writes_free(&writes, TRUE);
        for (guint i = 0; i < overwrites->len; i++) {
            OverwriteItem *item = g_ptr_array_index(overwrites, i);
            g_remove(item->new_path);
            if (item->backup_path != NULL &&
                g_file_test(item->backup_path, G_FILE_TEST_EXISTS))
                g_rename(item->backup_path, item->new_path);
        }
        g_ptr_array_free(overwrites, TRUE);
        g_ptr_array_free(groups, TRUE);
        g_free(own_name);
        g_free(own_dir);
        if (error == NULL)
            error = g_strdup(rh_err_str(err));
        *out_message = error;
        return ENTRY_FAILED;
    }

    entry_writes_free(&writes, FALSE);
    for (guint i = 0; i < overwrites->len; i++) {
        OverwriteItem *item = g_ptr_array_index(overwrites, i);
        if (item->backup_path != NULL)
            g_remove(item->backup_path);
    }
    g_ptr_array_free(overwrites, TRUE);
    g_ptr_array_free(groups, TRUE);
    g_free(own_name);
    g_free(own_dir);
    g_free(error);
    *out_message = NULL;
    return ENTRY_IMPORTED;
}

RhErr rh_import_execute(RhStore *store, const RhPlatformRules *rules,
                        const RhImportPlan *plan,
                        const RhImportExecOptions *options,
                        RhImportExecStats *out_stats)
{
    if (store == NULL || rules == NULL || plan == NULL || options == NULL ||
        options->root == NULL || options->source_dir == NULL)
        return RH_ERR_INVALID;

    RhImportExecStats stats = {0};
    RhErr result = RH_OK;
    guint total = plan->entries->len;

    for (guint i = 0; i < total; i++) {
        if (options->cancel != NULL && options->cancel(options->cancel_data)) {
            stats.cancelled = TRUE;
            result = RH_ERR_CANCELLED;
            break;
        }

        RhImportPlanEntry *entry = g_ptr_array_index(plan->entries, i);

        /* 续做：同一作业里已完成的条目不再碰磁盘。seq 单独不够——计划顺序
         * 可能因平台修正或多来源合并而变化，标签也可能重复（同一新游戏的
         * 多个附件都叫游戏名），seq 与来源标签都相同才认作同一条目。 */
        if (options->job_id > 0) {
            gchar *state = NULL;
            store_job_item_state_seq(store, options->job_id, (int)i,
                                     entry_label(entry), &state);
            gboolean finished = state != NULL &&
                (g_strcmp0(state, "imported") == 0 ||
                 g_strcmp0(state, "skipped") == 0);
            g_free(state);
            if (finished) {
                stats.imported++;
                if (options->progress != NULL)
                    options->progress(i + 1, total, entry->name,
                                      options->user_data);
                store_job_progress(store, options->job_id, (int)(i + 1));
                continue;
            }
        }

        gchar *message = NULL;
        guint renamed_this = 0;
        EntryOutcome outcome = execute_entry(store, rules, entry, options, i,
                                             &renamed_this, &stats, &message);
        if (outcome == ENTRY_IMPORTED) {
            stats.imported++;
            stats.renamed += renamed_this;
        } else if (outcome == ENTRY_SKIPPED) {
            stats.skipped++;
            mark_job_item(store, options, i, entry, "skipped", NULL, message);
        } else {
            stats.failed++;
            mark_job_item(store, options, i, entry, "failed", NULL, message);
        }
        g_free(message);

        if (options->progress != NULL)
            options->progress(i + 1, total, entry->name, options->user_data);
        if (options->job_id > 0)
            store_job_progress(store, options->job_id, (int)(i + 1));
    }

    if (options->job_id > 0) {
        if (stats.cancelled)
            store_job_set_state(store, options->job_id, "cancelled");
        else
            store_job_finish(store, options->job_id, NULL);
    }

    if (out_stats != NULL)
        *out_stats = stats;
    return result;
}
