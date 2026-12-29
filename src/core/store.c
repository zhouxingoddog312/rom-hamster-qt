#include "store.h"

#include <sqlite3.h>
#include <string.h>

#include "rh-records.h"
#include "store-schema.h"

#define RH_STORE_DOMAIN "romham/store"

struct RhStore {
    sqlite3 *db;
    int schema_version;
    gboolean read_only;
    gboolean in_tx;
};

static RhErr exec_sql(sqlite3 *db, const char *sql)
{
    char *msg = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &msg);
    if (rc != SQLITE_OK) {
        g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING,
              "sqlite: %s; statement: %s", msg != NULL ? msg : "?", sql);
        sqlite3_free(msg);
        return RH_ERR_DB;
    }
    return RH_OK;
}

static RhErr read_user_version(sqlite3 *db, int *out_version)
{
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &stmt, NULL) != SQLITE_OK)
        return RH_ERR_DB;

    RhErr err = RH_ERR_DB;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_version = sqlite3_column_int(stmt, 0);
        err = RH_OK;
    }
    sqlite3_finalize(stmt);
    return err;
}

static RhErr set_user_version(sqlite3 *db, int version)
{
    char sql[64];
    g_snprintf(sql, sizeof sql, "PRAGMA user_version=%d;", version);
    return exec_sql(db, sql);
}

/* 逐级迁移：只允许加表/加列/加索引（§3.4）。 */
static RhErr apply_migrations(sqlite3 *db, int from)
{
    int version = from;

    if (version < 2) {
        for (int i = 0; i < rh_schema_v2_sql_count; i++) {
            if (exec_sql(db, rh_schema_v2_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 2;
    }

    if (version < 3) {
        for (int i = 0; i < rh_schema_v3_sql_count; i++) {
            if (exec_sql(db, rh_schema_v3_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 3;
    }

    if (version < 4) {
        for (int i = 0; i < rh_schema_v4_sql_count; i++) {
            if (exec_sql(db, rh_schema_v4_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 4;
    }

    if (version < 5) {
        for (int i = 0; i < rh_schema_v5_sql_count; i++) {
            if (exec_sql(db, rh_schema_v5_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 5;
    }

    if (version < 6) {
        for (int i = 0; i < rh_schema_v6_sql_count; i++) {
            if (exec_sql(db, rh_schema_v6_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 6;
    }

    if (version < 7) {
        for (int i = 0; i < rh_schema_v7_sql_count; i++) {
            if (exec_sql(db, rh_schema_v7_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 7;
    }

    if (version < 8) {
        for (int i = 0; i < rh_schema_v8_sql_count; i++) {
            if (exec_sql(db, rh_schema_v8_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 8;
    }

    if (version < 9) {
        for (int i = 0; i < rh_schema_v9_sql_count; i++) {
            if (exec_sql(db, rh_schema_v9_sql[i]) != RH_OK)
                return RH_ERR_MIGRATE;
        }
        version = 9;
    }

    return set_user_version(db, version);
}

/* 旧库升级：单事务，失败回滚并保留原库。 */
static RhErr migrate_schema(sqlite3 *db, int from)
{
    if (exec_sql(db, "BEGIN IMMEDIATE;") != RH_OK)
        return RH_ERR_DB;

    RhErr err = apply_migrations(db, from);
    if (err == RH_OK) {
        if (exec_sql(db, "COMMIT;") != RH_OK) {
            exec_sql(db, "ROLLBACK;");
            return RH_ERR_MIGRATE;
        }
        return RH_OK;
    }

    exec_sql(db, "ROLLBACK;");
    return RH_ERR_MIGRATE;
}

/* 空库：建 v1 再按 migration[] 升到当前版本。FTS5 失败不阻断（§3.5）。 */
static RhErr create_schema(sqlite3 *db)
{
    if (exec_sql(db, "BEGIN IMMEDIATE;") != RH_OK)
        return RH_ERR_DB;

    for (int i = 0; i < rh_schema_v1_sql_count; i++) {
        if (exec_sql(db, rh_schema_v1_sql[i]) != RH_OK) {
            exec_sql(db, "ROLLBACK;");
            return RH_ERR_DB;
        }
    }

    for (int i = 0; i < rh_schema_fts_sql_count; i++) {
        if (exec_sql(db, rh_schema_fts_sql[i]) != RH_OK) {
            /* 当前 SQLite 缺少 FTS5 或 trigram：记录后继续 */
            g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_INFO,
                  "FTS5 不可用，全文检索降级为 LIKE");
            break;
        }
    }

    if (set_user_version(db, 1) != RH_OK ||
        apply_migrations(db, 1) != RH_OK) {
        exec_sql(db, "ROLLBACK;");
        return RH_ERR_DB;
    }

    if (exec_sql(db, "COMMIT;") != RH_OK) {
        exec_sql(db, "ROLLBACK;");
        return RH_ERR_DB;
    }
    return RH_OK;
}

RhStore *store_open(const char *path, RhErr *out_err)
{
    RhErr err = RH_OK;
    sqlite3 *db = NULL;

    if (out_err != NULL)
        *out_err = RH_OK;

    if (path == NULL || path[0] == '\0') {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return NULL;
    }

    if (sqlite3_open_v2(path, &db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK) {
        g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "无法打开库文件: %s",
              db != NULL ? sqlite3_errmsg(db) : "unknown");
        sqlite3_close(db);
        if (out_err != NULL)
            *out_err = RH_ERR_DB;
        return NULL;
    }

    sqlite3_busy_timeout(db, 5000);

    if (exec_sql(db, "PRAGMA journal_mode=WAL;") != RH_OK ||
        exec_sql(db, "PRAGMA foreign_keys=ON;") != RH_OK ||
        exec_sql(db, "PRAGMA synchronous=NORMAL;") != RH_OK) {
        err = RH_ERR_DB;
        goto fail;
    }

    int version = 0;
    if ((err = read_user_version(db, &version)) != RH_OK)
        goto fail;

    gboolean read_only = FALSE;

    if (version == 0) {
        if ((err = create_schema(db)) != RH_OK)
            goto fail;
        version = RH_SCHEMA_VERSION;
    } else if (version > RH_SCHEMA_VERSION) {
        /* 降级防护：更高版本的库只读打开，绝不写入 */
        sqlite3_close(db);
        db = NULL;
        if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
            g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "无法以只读方式打开库文件");
            sqlite3_close(db);
            if (out_err != NULL)
                *out_err = RH_ERR_DB;
            return NULL;
        }
        sqlite3_busy_timeout(db, 5000);
        read_only = TRUE;
        g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING,
              "库 schema v%d 高于本程序 v%d，已只读打开", version, RH_SCHEMA_VERSION);
    } else if (version < RH_SCHEMA_VERSION) {
        if ((err = migrate_schema(db, version)) != RH_OK)
            goto fail;
        version = RH_SCHEMA_VERSION;
    }

    RhStore *store = g_new0(RhStore, 1);
    store->db = db;
    store->schema_version = version;
    store->read_only = read_only;
    return store;

fail:
    if (out_err != NULL)
        *out_err = err;
    sqlite3_close(db);
    return NULL;
}

void store_close(RhStore *store)
{
    if (store == NULL)
        return;
    sqlite3_close(store->db);
    g_free(store);
}

int store_schema_version(const RhStore *store)
{
    return store != NULL ? store->schema_version : 0;
}

gboolean store_is_read_only(const RhStore *store)
{
    return store != NULL ? store->read_only : TRUE;
}

gboolean store_in_transaction(const RhStore *store)
{
    return store != NULL && store->in_tx;
}

/* ===========================================================================
 * 内部工具
 * ========================================================================= */

static RhErr ensure_writable(const RhStore *store)
{
    if (store == NULL)
        return RH_ERR_INVALID;
    return store->read_only ? RH_ERR_SCHEMA_TOO_NEW : RH_OK;
}

static RhErr prepare(sqlite3 *db, const char *sql, sqlite3_stmt **stmt)
{
    if (sqlite3_prepare_v2(db, sql, -1, stmt, NULL) != SQLITE_OK) {
        g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "prepare 失败: %s",
              sqlite3_errmsg(db));
        *stmt = NULL;
        return RH_ERR_DB;
    }
    return RH_OK;
}

static void bind_text(sqlite3_stmt *stmt, int index, const char *value)
{
    if (value != NULL)
        sqlite3_bind_text(stmt, index, value, -1, SQLITE_TRANSIENT);
    else
        sqlite3_bind_null(stmt, index);
}

/* 原始字节列：NULL 表示旧库未回填；空 GBytes 表示合法的零字节路径。 */
static void bind_blob(sqlite3_stmt *stmt, int index, GBytes *bytes)
{
    if (bytes == NULL) {
        sqlite3_bind_null(stmt, index);
        return;
    }
    gsize len = 0;
    const void *data = g_bytes_get_data(bytes, &len);
    sqlite3_bind_blob(stmt, index, data, (int)len, SQLITE_TRANSIENT);
}

static GBytes *column_bytes(sqlite3_stmt *stmt, int index)
{
    if (sqlite3_column_type(stmt, index) == SQLITE_NULL)
        return NULL;
    const void *data = sqlite3_column_blob(stmt, index);
    int len = sqlite3_column_bytes(stmt, index);
    if (data == NULL || len <= 0)
        return g_bytes_new("", 0);
    return g_bytes_new(data, (gsize)len);
}

static void bind_int_or_null(sqlite3_stmt *stmt, int index, gint value)
{
    if (value != 0)
        sqlite3_bind_int(stmt, index, value);
    else
        sqlite3_bind_null(stmt, index);
}

static void bind_real_or_null(sqlite3_stmt *stmt, int index, gdouble value)
{
    if (value != 0.0)
        sqlite3_bind_double(stmt, index, value);
    else
        sqlite3_bind_null(stmt, index);
}

static gchar *column_str(sqlite3_stmt *stmt, int index)
{
    return sqlite3_column_type(stmt, index) == SQLITE_NULL
               ? NULL
               : g_strdup((const gchar *)sqlite3_column_text(stmt, index));
}

/* ===========================================================================
 * 事务
 * ========================================================================= */

RhErr store_begin(RhStore *store)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (store->in_tx)
        return RH_OK;

    if (exec_sql(store->db, "BEGIN IMMEDIATE;") != RH_OK)
        return RH_ERR_DB;

    store->in_tx = TRUE;
    return RH_OK;
}

RhErr store_commit(RhStore *store)
{
    if (store == NULL || !store->in_tx)
        return RH_ERR_INVALID;

    RhErr err = exec_sql(store->db, "COMMIT;") == RH_OK ? RH_OK : RH_ERR_DB;
    store->in_tx = FALSE;
    if (err != RH_OK)
        exec_sql(store->db, "ROLLBACK;");
    return err;
}

RhErr store_rollback(RhStore *store)
{
    if (store == NULL || !store->in_tx)
        return RH_ERR_INVALID;

    RhErr err = exec_sql(store->db, "ROLLBACK;") == RH_OK ? RH_OK : RH_ERR_DB;
    store->in_tx = FALSE;
    return err;
}

/* ===========================================================================
 * 写入
 * ========================================================================= */

static RhErr insert_roms(RhStore *store, const char *game_id, const GPtrArray *roms)
{
    if (roms == NULL)
        return RH_OK;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO roms (game_id, filename, disc_no, size,"
                        " crc32, md5, sha1, sort, filename_raw, dat_id, dat_name,"
                        " canon_sha1, canon_crc32, canon_size)"
                        " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?);",
                        &stmt);
    if (err != RH_OK)
        return err;

    for (guint i = 0; i < roms->len; i++) {
        const RhRomFile *rom = g_ptr_array_index(roms, i);
        if (rom == NULL || rom->filename == NULL) {
            err = RH_ERR_INVALID;
            break;
        }

        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        bind_text(stmt, 1, game_id);
        bind_text(stmt, 2, rom->filename);
        bind_int_or_null(stmt, 3, rom->disc_no);
        if (rom->has_size)
            sqlite3_bind_int64(stmt, 4, rom->size);
        else
            sqlite3_bind_null(stmt, 4);
        bind_text(stmt, 5, rom->crc32);
        bind_text(stmt, 6, rom->md5);
        bind_text(stmt, 7, rom->sha1);
        sqlite3_bind_int(stmt, 8, rom->sort);
        bind_blob(stmt, 9, rom->filename_raw);
        if (rom->dat_id != 0)
            sqlite3_bind_int64(stmt, 10, rom->dat_id);
        else
            sqlite3_bind_null(stmt, 10);
        bind_text(stmt, 11, rom->dat_name);
        bind_text(stmt, 12, rom->canon_sha1);
        bind_text(stmt, 13, rom->canon_crc32);
        if (rom->canon_size > 0)
            sqlite3_bind_int64(stmt, 14, rom->canon_size);
        else
            sqlite3_bind_null(stmt, 14);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "写 roms 失败: %s",
                  sqlite3_errmsg(store->db));
            err = RH_ERR_DB;
            break;
        }
    }

    sqlite3_finalize(stmt);
    return err;
}

static RhErr insert_media(RhStore *store, const char *game_id, const GPtrArray *media)
{
    if (media == NULL)
        return RH_OK;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO media (game_id, kind, filename, size, sort,"
                        " filename_raw, crc32, sha1)"
                        " VALUES (?,?,?,?,?,?,?,?);",
                        &stmt);
    if (err != RH_OK)
        return err;

    for (guint i = 0; i < media->len; i++) {
        const RhMediaFile *item = g_ptr_array_index(media, i);
        if (item == NULL || item->filename == NULL || !rh_media_kind_valid(item->kind)) {
            err = RH_ERR_INVALID;
            break;
        }

        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        bind_text(stmt, 1, game_id);
        bind_text(stmt, 2, item->kind);
        bind_text(stmt, 3, item->filename);
        if (item->has_size)
            sqlite3_bind_int64(stmt, 4, item->size);
        else
            sqlite3_bind_null(stmt, 4);
        sqlite3_bind_int(stmt, 5, item->sort);
        bind_blob(stmt, 6, item->filename_raw);
        bind_text(stmt, 7, item->crc32);
        bind_text(stmt, 8, item->sha1);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "写 media 失败: %s",
                  sqlite3_errmsg(store->db));
            err = RH_ERR_DB;
            break;
        }
    }

    sqlite3_finalize(stmt);
    return err;
}

static RhErr insert_tags(RhStore *store, const char *game_id, const GPtrArray *tags)
{
    if (tags == NULL)
        return RH_OK;

    sqlite3_stmt *upsert = NULL;
    sqlite3_stmt *select = NULL;
    sqlite3_stmt *link = NULL;
    RhErr err = prepare(store->db, "INSERT OR IGNORE INTO tags (name) VALUES (?);", &upsert);
    if (err == RH_OK)
        err = prepare(store->db, "SELECT id FROM tags WHERE name = ?;", &select);
    if (err == RH_OK)
        err = prepare(store->db, "INSERT OR IGNORE INTO game_tags (game_id, tag_id) VALUES (?,?);", &link);

    for (guint i = 0; err == RH_OK && i < tags->len; i++) {
        const char *name = g_ptr_array_index(tags, i);
        if (name == NULL || name[0] == '\0') {
            err = RH_ERR_INVALID;
            break;
        }

        sqlite3_reset(upsert);
        sqlite3_clear_bindings(upsert);
        bind_text(upsert, 1, name);
        if (sqlite3_step(upsert) != SQLITE_DONE) {
            err = RH_ERR_DB;
            break;
        }

        sqlite3_reset(select);
        sqlite3_clear_bindings(select);
        bind_text(select, 1, name);
        if (sqlite3_step(select) != SQLITE_ROW) {
            err = RH_ERR_DB;
            break;
        }
        sqlite3_int64 tag_id = sqlite3_column_int64(select, 0);

        sqlite3_reset(link);
        sqlite3_clear_bindings(link);
        bind_text(link, 1, game_id);
        sqlite3_bind_int64(link, 2, tag_id);
        if (sqlite3_step(link) != SQLITE_DONE) {
            err = RH_ERR_DB;
            break;
        }
    }

    sqlite3_finalize(upsert);
    sqlite3_finalize(select);
    sqlite3_finalize(link);
    return err;
}

static RhErr insert_game_row(RhStore *store, const RhGame *game)
{
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO games (id, platform, name, game_main_name, dir_path,"
                        " developer, publisher, year, genre, players, rating, region,"
                        " description, is_multi_disc, is_arcade, rom_format, rom_status,"
                        " dat_source, patch_type, dir_path_raw, created_at, updated_at)"
                        " VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,"
                        " COALESCE(?, strftime('%Y-%m-%dT%H:%M:%SZ','now')),"
                        " strftime('%Y-%m-%dT%H:%M:%SZ','now'));",
                        &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, game->id);
    bind_text(stmt, 2, game->platform);
    bind_text(stmt, 3, game->name);
    bind_text(stmt, 4, game->game_main_name);
    bind_text(stmt, 5, game->dir_path);
    bind_text(stmt, 6, game->developer);
    bind_text(stmt, 7, game->publisher);
    bind_int_or_null(stmt, 8, game->year);
    bind_text(stmt, 9, game->genre);
    bind_int_or_null(stmt, 10, game->players);
    bind_real_or_null(stmt, 11, game->rating);
    bind_text(stmt, 12, game->region);
    bind_text(stmt, 13, game->description);
    sqlite3_bind_int(stmt, 14, game->is_multi_disc ? 1 : 0);
    sqlite3_bind_int(stmt, 15, game->is_arcade ? 1 : 0);
    bind_text(stmt, 16, game->rom_format);
    bind_text(stmt, 17, game->rom_status);
    bind_text(stmt, 18, game->dat_source);
    bind_text(stmt, 19, game->patch_type);
    bind_blob(stmt, 20, game->dir_path_raw);
    bind_text(stmt, 21, game->created_at);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    if (err != RH_OK)
        g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "写 games 失败: %s",
              sqlite3_errmsg(store->db));
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_game_insert(RhStore *store, const RhGame *game,
                        const GPtrArray *roms, const GPtrArray *media,
                        const GPtrArray *tags)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game == NULL || game->id == NULL || game->platform == NULL ||
        game->name == NULL || game->dir_path == NULL)
        return RH_ERR_INVALID;

    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    err = insert_game_row(store, game);
    if (err == RH_OK)
        err = insert_roms(store, game->id, roms);
    if (err == RH_OK)
        err = insert_media(store, game->id, media);
    if (err == RH_OK)
        err = insert_tags(store, game->id, tags);

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_game_update(RhStore *store, const RhGame *game)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game == NULL || game->id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE games SET platform = ?, name = ?, game_main_name = ?,"
                  " dir_path = ?, developer = ?, publisher = ?, year = ?, genre = ?,"
                  " players = ?, rating = ?, region = ?, description = ?,"
                  " is_multi_disc = ?, is_arcade = ?, rom_format = ?, rom_status = ?,"
                  " dat_source = ?, patch_type = ?, dir_path_raw = ?,"
                  " updated_at = strftime('%Y-%m-%dT%H:%M:%SZ','now')"
                  " WHERE id = ?;",
                  &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, game->platform);
    bind_text(stmt, 2, game->name);
    bind_text(stmt, 3, game->game_main_name);
    bind_text(stmt, 4, game->dir_path);
    bind_text(stmt, 5, game->developer);
    bind_text(stmt, 6, game->publisher);
    bind_int_or_null(stmt, 7, game->year);
    bind_text(stmt, 8, game->genre);
    bind_int_or_null(stmt, 9, game->players);
    bind_real_or_null(stmt, 10, game->rating);
    bind_text(stmt, 11, game->region);
    bind_text(stmt, 12, game->description);
    sqlite3_bind_int(stmt, 13, game->is_multi_disc ? 1 : 0);
    sqlite3_bind_int(stmt, 14, game->is_arcade ? 1 : 0);
    bind_text(stmt, 15, game->rom_format);
    bind_text(stmt, 16, game->rom_status);
    bind_text(stmt, 17, game->dat_source);
    bind_text(stmt, 18, game->patch_type);
    bind_blob(stmt, 19, game->dir_path_raw);
    bind_text(stmt, 20, game->id);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

RhErr store_game_append_media(RhStore *store, const RhGame *game,
                              const GPtrArray *media)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game == NULL || game->id == NULL || media == NULL)
        return RH_ERR_INVALID;

    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    err = insert_media(store, game->id, media);
    if (err == RH_OK)
        err = store_game_update(store, game);

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_game_append_roms(RhStore *store, const char *game_id,
                             const GPtrArray *roms, const GPtrArray *media)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL)
        return RH_ERR_INVALID;

    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    err = insert_roms(store, game_id, roms);
    if (err == RH_OK)
        err = insert_media(store, game_id, media);
    if (err == RH_OK) {
        sqlite3_stmt *stmt = NULL;
        err = prepare(store->db,
                      "UPDATE games SET updated_at ="
                      " strftime('%Y-%m-%dT%H:%M:%SZ','now') WHERE id = ?;",
                      &stmt);
        if (err == RH_OK) {
            bind_text(stmt, 1, game_id);
            if (sqlite3_step(stmt) != SQLITE_DONE)
                err = RH_ERR_DB;
            sqlite3_finalize(stmt);
        }
    }

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_game_delete(RhStore *store, const char *id)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    if ((err = prepare(store->db, "DELETE FROM games WHERE id = ?;", &stmt)) != RH_OK)
        return err;

    bind_text(stmt, 1, id);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

RhErr store_delete_file_row(RhStore *store, const char *dir_path,
                            const char *filename, const char *kind)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (dir_path == NULL || filename == NULL)
        return RH_ERR_INVALID;

    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    sqlite3_stmt *stmt = NULL;
    if (kind == NULL) {
        err = prepare(store->db,
                      "DELETE FROM roms WHERE filename = ? AND game_id IN"
                      " (SELECT id FROM games WHERE dir_path = ?);", &stmt);
    } else {
        err = prepare(store->db,
                      "DELETE FROM media WHERE filename = ? AND kind = ?"
                      " AND game_id IN (SELECT id FROM games WHERE dir_path = ?);",
                      &stmt);
    }
    if (err == RH_OK) {
        bind_text(stmt, 1, filename);
        if (kind == NULL) {
            bind_text(stmt, 2, dir_path);
        } else {
            bind_text(stmt, 2, kind);
            bind_text(stmt, 3, dir_path);
        }
        if (sqlite3_step(stmt) != SQLITE_DONE)
            err = RH_ERR_DB;
        sqlite3_finalize(stmt);
    }

    if (err == RH_OK) {
        /* 文件行删光后不留下空游戏。 */
        err = prepare(store->db,
                      "DELETE FROM games WHERE dir_path = ?"
                      " AND id NOT IN (SELECT game_id FROM roms)"
                      " AND id NOT IN (SELECT game_id FROM media);", &stmt);
        if (err == RH_OK) {
            bind_text(stmt, 1, dir_path);
            if (sqlite3_step(stmt) != SQLITE_DONE)
                err = RH_ERR_DB;
            sqlite3_finalize(stmt);
        }
    }

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_rename_file_row(RhStore *store, const char *game_id,
                            const char *kind, const char *old_name,
                            const char *new_name)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || old_name == NULL || new_name == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    if (kind == NULL) {
        err = prepare(store->db,
                      "UPDATE roms SET filename = ?, filename_raw = NULL"
                      " WHERE game_id = ? AND filename = ?;", &stmt);
    } else {
        err = prepare(store->db,
                      "UPDATE media SET filename = ?, filename_raw = NULL"
                      " WHERE game_id = ? AND kind = ? AND filename = ?;", &stmt);
    }
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, new_name);
    bind_text(stmt, 2, game_id);
    if (kind == NULL) {
        bind_text(stmt, 3, old_name);
    } else {
        bind_text(stmt, 3, kind);
        bind_text(stmt, 4, old_name);
    }

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_CONSTRAINT)
        err = RH_ERR_EXISTS;
    else if (rc != SQLITE_DONE)
        err = RH_ERR_DB;
    else if (sqlite3_changes(store->db) == 0)
        err = RH_ERR_NOT_FOUND;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_rom_replace_hashes(RhStore *store, const char *game_id,
                               const char *filename, gint64 size,
                               const char *crc32, const char *md5,
                               const char *sha1)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || filename == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE roms SET size = ?, crc32 = ?, md5 = ?, sha1 = ?,"
                  " canon_sha1 = NULL WHERE game_id = ? AND filename = ?;",
                  &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, size);
    bind_text(stmt, 2, crc32);
    bind_text(stmt, 3, md5);
    bind_text(stmt, 4, sha1);
    bind_text(stmt, 5, game_id);
    bind_text(stmt, 6, filename);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    if (err == RH_OK && sqlite3_changes(store->db) == 0)
        err = RH_ERR_NOT_FOUND;
    sqlite3_finalize(stmt);
    return err;
}

/* ===========================================================================
 * 读取
 * ========================================================================= */

gboolean store_game_id_exists(RhStore *store, const char *id, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL || id == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return FALSE;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, "SELECT 1 FROM games WHERE id = ? LIMIT 1;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return FALSE;
    }
    bind_text(stmt, 1, id);
    gboolean exists = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return exists;
}

#define GAME_COLUMNS                                                        \
    "id, platform, name, game_main_name, dir_path, developer, publisher,"   \
    " year, genre, players, rating, region, description, is_multi_disc,"   \
    " is_arcade, rom_format, rom_status, dat_source, patch_type,"          \
    " created_at, updated_at, dir_path_raw"

static RhGame *read_game_row(sqlite3_stmt *stmt)
{
    RhGame *game = rh_game_new();
    game->id = column_str(stmt, 0);
    game->platform = column_str(stmt, 1);
    game->name = column_str(stmt, 2);
    game->game_main_name = column_str(stmt, 3);
    game->dir_path = column_str(stmt, 4);
    game->developer = column_str(stmt, 5);
    game->publisher = column_str(stmt, 6);
    game->year = sqlite3_column_type(stmt, 7) == SQLITE_NULL ? 0 : sqlite3_column_int(stmt, 7);
    game->genre = column_str(stmt, 8);
    game->players = sqlite3_column_type(stmt, 9) == SQLITE_NULL ? 0 : sqlite3_column_int(stmt, 9);
    game->rating = sqlite3_column_type(stmt, 10) == SQLITE_NULL ? 0.0 : sqlite3_column_double(stmt, 10);
    game->region = column_str(stmt, 11);
    game->description = column_str(stmt, 12);
    game->is_multi_disc = sqlite3_column_int(stmt, 13) != 0;
    game->is_arcade = sqlite3_column_int(stmt, 14) != 0;

    g_free(game->rom_format);
    game->rom_format = column_str(stmt, 15);
    g_free(game->rom_status);
    game->rom_status = column_str(stmt, 16);
    game->dat_source = column_str(stmt, 17);
    g_free(game->patch_type);
    game->patch_type = column_str(stmt, 18);
    game->created_at = column_str(stmt, 19);
    game->updated_at = column_str(stmt, 20);
    game->dir_path_raw = column_bytes(stmt, 21);
    return game;
}

RhGame *store_game_get(RhStore *store, const char *id, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL || id == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return NULL;
    }

    gchar *sql = g_strdup_printf("SELECT " GAME_COLUMNS " FROM games WHERE id = ?;");
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    g_free(sql);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return NULL;
    }

    bind_text(stmt, 1, id);
    RhGame *game = NULL;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        game = read_game_row(stmt);
    } else if (rc != SQLITE_DONE) {
        err = RH_ERR_DB;
    }

    sqlite3_finalize(stmt);
    if (out_err != NULL)
        *out_err = err;
    return game;
}

RhGame *store_game_get_by_dir(RhStore *store, const char *dir_path,
                              RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL || dir_path == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return NULL;
    }

    gchar *sql = g_strdup_printf(
        "SELECT " GAME_COLUMNS " FROM games WHERE dir_path = ?"
        " ORDER BY id LIMIT 1;");
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    g_free(sql);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return NULL;
    }

    bind_text(stmt, 1, dir_path);
    RhGame *game = NULL;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        game = read_game_row(stmt);
    } else if (rc != SQLITE_DONE) {
        err = RH_ERR_DB;
    }

    sqlite3_finalize(stmt);
    if (out_err != NULL)
        *out_err = err;
    return game;
}

GPtrArray *store_roms_for_game(RhStore *store, const char *id, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *roms = g_ptr_array_new_with_free_func(rh_rom_file_free_func);
    if (store == NULL || id == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return roms;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT filename, disc_no, size, crc32, md5, sha1, sort,"
                        " filename_raw, dat_id, dat_name, canon_sha1,"
                        " canon_crc32, canon_size"
                        " FROM roms WHERE game_id = ? ORDER BY sort, filename;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return roms;
    }

    bind_text(stmt, 1, id);
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhRomFile *rom = rh_rom_file_new();
        rom->filename = column_str(stmt, 0);
        rom->disc_no = sqlite3_column_type(stmt, 1) == SQLITE_NULL ? 0 : sqlite3_column_int(stmt, 1);
        rom->has_size = sqlite3_column_type(stmt, 2) != SQLITE_NULL;
        rom->size = rom->has_size ? sqlite3_column_int64(stmt, 2) : 0;
        rom->crc32 = column_str(stmt, 3);
        rom->md5 = column_str(stmt, 4);
        rom->sha1 = column_str(stmt, 5);
        rom->sort = sqlite3_column_int(stmt, 6);
        rom->filename_raw = column_bytes(stmt, 7);
        rom->dat_id = sqlite3_column_type(stmt, 8) == SQLITE_NULL
                          ? 0 : sqlite3_column_int64(stmt, 8);
        rom->dat_name = column_str(stmt, 9);
        rom->canon_sha1 = column_str(stmt, 10);
        rom->canon_crc32 = column_str(stmt, 11);
        rom->canon_size = sqlite3_column_type(stmt, 12) == SQLITE_NULL
                              ? 0 : sqlite3_column_int64(stmt, 12);
        g_ptr_array_add(roms, rom);
    }
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    return roms;
}

RhErr store_rom_set_disc(RhStore *store, const char *game_id,
                         const char *filename, int disc_no)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || filename == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db, "UPDATE roms SET disc_no = ?"
                             " WHERE game_id = ? AND filename = ?;", &stmt);
    if (err != RH_OK)
        return err;

    if (disc_no > 0)
        sqlite3_bind_int(stmt, 1, disc_no);
    else
        sqlite3_bind_null(stmt, 1);
    bind_text(stmt, 2, game_id);
    bind_text(stmt, 3, filename);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

GPtrArray *store_media_for_game(RhStore *store, const char *id, const char *kind,
                                RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *media = g_ptr_array_new_with_free_func(rh_media_file_free_func);
    if (store == NULL || id == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return media;
    }
    if (kind != NULL && !rh_media_kind_valid(kind)) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return media;
    }

    const char *sql = kind == NULL
        ? "SELECT kind, filename, size, sort, filename_raw, crc32, sha1"
          " FROM media WHERE game_id = ?"
          " ORDER BY kind, sort, filename;"
        : "SELECT kind, filename, size, sort, filename_raw, crc32, sha1"
          " FROM media WHERE game_id = ? AND kind = ?"
          " ORDER BY sort, filename;";

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return media;
    }

    bind_text(stmt, 1, id);
    if (kind != NULL)
        bind_text(stmt, 2, kind);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhMediaFile *item = rh_media_file_new();
        item->kind = column_str(stmt, 0);
        item->filename = column_str(stmt, 1);
        item->has_size = sqlite3_column_type(stmt, 2) != SQLITE_NULL;
        item->size = item->has_size ? sqlite3_column_int64(stmt, 2) : 0;
        item->sort = sqlite3_column_int(stmt, 3);
        item->filename_raw = column_bytes(stmt, 4);
        item->crc32 = column_str(stmt, 5);
        item->sha1 = column_str(stmt, 6);
        g_ptr_array_add(media, item);
    }
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    return media;
}

GPtrArray *store_tags_for_game(RhStore *store, const char *id, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *tags = g_ptr_array_new_with_free_func(g_free);
    if (store == NULL || id == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return tags;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT t.name FROM tags t"
                        " JOIN game_tags gt ON gt.tag_id = t.id"
                        " WHERE gt.game_id = ? ORDER BY t.name;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return tags;
    }

    bind_text(stmt, 1, id);
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        g_ptr_array_add(tags, column_str(stmt, 0));
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    return tags;
}

/* WHERE 子句构建：M3 的 13 个筛选维度（§3、§4） */
static gchar *build_where(const RhGameFilter *filter, GPtrArray *params,
                          gboolean *join_tags)
{
    GString *where = g_string_new(NULL);
    *join_tags = FALSE;

#define RH_WHERE_AND() \
    g_string_append(where, where->len ? " AND " : " WHERE ")

    if (filter != NULL && filter->platform != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.platform = ?");
        g_ptr_array_add(params, g_strdup(filter->platform));
    }
    if (filter != NULL && filter->rom_status != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.rom_status = ?");
        g_ptr_array_add(params, g_strdup(filter->rom_status));
    }
    if (filter != NULL && filter->genre != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.genre = ?");
        g_ptr_array_add(params, g_strdup(filter->genre));
    }
    if (filter != NULL && filter->developer != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.developer = ?");
        g_ptr_array_add(params, g_strdup(filter->developer));
    }
    if (filter != NULL && filter->publisher != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.publisher = ?");
        g_ptr_array_add(params, g_strdup(filter->publisher));
    }
    if (filter != NULL && filter->region != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.region = ?");
        g_ptr_array_add(params, g_strdup(filter->region));
    }
    if (filter != NULL && filter->patch_type != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.patch_type = ?");
        g_ptr_array_add(params, g_strdup(filter->patch_type));
    }
    if (filter != NULL && filter->rom_format != NULL) {
        RH_WHERE_AND();
        g_string_append(where, "g.rom_format = ?");
        g_ptr_array_add(params, g_strdup(filter->rom_format));
    }
    if (filter != NULL && filter->search != NULL && filter->search[0] != '\0') {
        RH_WHERE_AND();
        g_string_append(where, "(g.name LIKE ? OR g.game_main_name LIKE ?)");
        gchar *pattern = g_strdup_printf("%%%s%%", filter->search);
        g_ptr_array_add(params, pattern);
        g_ptr_array_add(params, g_strdup(pattern));
    }
    if (filter != NULL && filter->tag != NULL) {
        *join_tags = TRUE;
        RH_WHERE_AND();
        g_string_append(where,
                        "g.id IN (SELECT gt.game_id FROM game_tags gt"
                        " JOIN tags t ON t.id = gt.tag_id WHERE t.name = ?)");
        g_ptr_array_add(params, g_strdup(filter->tag));
    }
    if (filter != NULL && filter->tags != NULL && filter->n_tags > 0) {
        *join_tags = TRUE;
        RH_WHERE_AND();
        g_string_append(where,
                        "g.id IN (SELECT gt.game_id FROM game_tags gt"
                        " JOIN tags t ON t.id = gt.tag_id WHERE t.name IN (");
        for (int i = 0; i < filter->n_tags; i++) {
            if (i > 0)
                g_string_append_c(where, ',');
            g_string_append_c(where, '?');
            g_ptr_array_add(params, g_strdup(filter->tags[i]));
        }
        g_string_append(where, "))");
    }
    if (filter != NULL && filter->year_from > 0) {
        RH_WHERE_AND();
        g_string_append_printf(where, "g.year >= %d", filter->year_from);
    }
    if (filter != NULL && filter->year_to > 0) {
        RH_WHERE_AND();
        g_string_append_printf(where, "g.year <= %d", filter->year_to);
    }
    if (filter != NULL && (filter->multi == 1 || filter->multi == 2)) {
        RH_WHERE_AND();
        g_string_append_printf(where, "g.is_multi_disc = %d",
                               filter->multi == 1 ? 1 : 0);
    }
    if (filter != NULL && (filter->has_patch == 1 || filter->has_patch == 2)) {
        RH_WHERE_AND();
        if (filter->has_patch == 1) {
            g_string_append(where,
                            "(g.patch_type <> '' OR EXISTS (SELECT 1 FROM media m"
                            " WHERE m.game_id = g.id AND m.kind = 'patcher'))");
        } else {
            g_string_append(where,
                            "(g.patch_type = '' AND NOT EXISTS (SELECT 1 FROM media m"
                            " WHERE m.game_id = g.id AND m.kind = 'patcher'))");
        }
    }

#undef RH_WHERE_AND
    return g_string_free(where, FALSE);
}

static const char *order_clause(const RhGameFilter *filter)
{
    const char *column = "g.name";
    if (filter != NULL && filter->order_by != NULL) {
        if (g_strcmp0(filter->order_by, "year") == 0)
            column = "g.year";
        else if (g_strcmp0(filter->order_by, "rating") == 0)
            column = "g.rating";
        else if (g_strcmp0(filter->order_by, "updated") == 0)
            column = "g.updated_at";
        else if (g_strcmp0(filter->order_by, "discs") == 0)
            column = "discs";
    }

    gboolean desc = filter != NULL && filter->descending;
    if (g_strcmp0(column, "g.name") == 0)
        return desc ? "g.name DESC" : "g.name ASC";
    if (g_strcmp0(column, "g.year") == 0)
        return desc ? "g.year DESC, g.name ASC" : "g.year ASC, g.name ASC";
    if (g_strcmp0(column, "g.rating") == 0)
        return desc ? "g.rating DESC, g.name ASC" : "g.rating ASC, g.name ASC";
    if (g_strcmp0(column, "discs") == 0) {
        return desc
            ? "(SELECT COUNT(DISTINCT r.disc_no) FROM roms r"
              " WHERE r.game_id = g.id AND r.disc_no IS NOT NULL) DESC, g.name ASC"
            : "(SELECT COUNT(DISTINCT r.disc_no) FROM roms r"
              " WHERE r.game_id = g.id AND r.disc_no IS NOT NULL) ASC, g.name ASC";
    }
    return desc ? "g.updated_at DESC, g.name ASC" : "g.updated_at ASC, g.name ASC";
}

GPtrArray *store_games_list(RhStore *store, const RhGameFilter *filter, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *games = g_ptr_array_new_with_free_func(rh_game_free_func);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return games;
    }

    GPtrArray *params = g_ptr_array_new_with_free_func(g_free);
    gboolean join_tags = FALSE;
    gchar *where = build_where(filter, params, &join_tags);
    (void)join_tags;

    int limit = (filter != NULL && filter->limit > 0) ? filter->limit : 200;
    if (filter != NULL && filter->limit == -1)
        limit = -1; /* 不限（导出等内部遍历）；SQLite 的 LIMIT -1 即无上限 */
    int offset = (filter != NULL && filter->offset > 0) ? filter->offset : 0;

    gchar *sql = g_strdup_printf("SELECT " GAME_COLUMNS " FROM games g%s ORDER BY %s"
                                 " LIMIT ? OFFSET ?;",
                                 where, order_clause(filter));
    g_free(where);

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    g_free(sql);
    if (err != RH_OK) {
        g_ptr_array_free(params, TRUE);
        if (out_err != NULL)
            *out_err = err;
        return games;
    }

    int index = 1;
    for (guint i = 0; i < params->len; i++)
        bind_text(stmt, index++, g_ptr_array_index(params, i));
    sqlite3_bind_int(stmt, index++, limit);
    sqlite3_bind_int(stmt, index++, offset);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        g_ptr_array_add(games, read_game_row(stmt));
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    g_ptr_array_free(params, TRUE);
    return games;
}

gint64 store_games_count(RhStore *store, const RhGameFilter *filter, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return -1;
    }

    GPtrArray *params = g_ptr_array_new_with_free_func(g_free);
    gboolean join_tags = FALSE;
    gchar *where = build_where(filter, params, &join_tags);
    (void)join_tags;

    gchar *sql = g_strdup_printf("SELECT COUNT(*) FROM games g%s;", where);
    g_free(where);

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    g_free(sql);
    if (err != RH_OK) {
        g_ptr_array_free(params, TRUE);
        if (out_err != NULL)
            *out_err = err;
        return -1;
    }

    for (guint i = 0; i < params->len; i++)
        bind_text(stmt, (int)i + 1, g_ptr_array_index(params, i));

    gint64 count = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        count = sqlite3_column_int64(stmt, 0);
    else if (out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    g_ptr_array_free(params, TRUE);
    return count;
}

/* ===========================================================================
 * 重复文件识别
 * ========================================================================= */

/* 行布局：key,size,game_id,game_name,platform,dir_path,filename,
 *         filename_raw,dir_path_raw,sha1[,canon_sha1|kind] */
static RhDupMember *read_dup_member(sqlite3_stmt *stmt, gboolean media)
{
    RhDupMember *member = rh_dup_member_new();
    member->size = sqlite3_column_int64(stmt, 1);
    member->game_id = column_str(stmt, 2);
    member->game_name = column_str(stmt, 3);
    member->platform = column_str(stmt, 4);
    member->dir_path = column_str(stmt, 5);
    member->filename = column_str(stmt, 6);
    member->filename_raw = column_bytes(stmt, 7);
    member->dir_path_raw = column_bytes(stmt, 8);
    if (media) {
        member->kind = column_str(stmt, 9);
        member->sha1 = column_str(stmt, 10);
    } else {
        member->sha1 = column_str(stmt, 9);
        member->canon_sha1 = column_str(stmt, 10);
    }
    return member;
}

static void flush_dup_group(GPtrArray *groups, RhDupGroup *group)
{
    if (group == NULL)
        return;
    if (group->members->len > 1)
        g_ptr_array_add(groups, group);
    else
        rh_dup_group_free(group);
}

static GPtrArray *dup_groups_query(RhStore *store, const char *sql,
                                   const char *platform, gboolean media,
                                   RhErr *out_err)
{
    GPtrArray *groups = g_ptr_array_new_with_free_func(rh_dup_group_free_func);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return groups;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return groups;
    }
    if (platform != NULL)
        bind_text(stmt, 1, platform);

    gchar *current_key = NULL;
    gchar *current_platform = NULL;
    gint64 current_size = 0;
    RhDupGroup *current = NULL;

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const gchar *key = (const gchar *)sqlite3_column_text(stmt, 0);
        const gchar *platform_value =
            (const gchar *)sqlite3_column_text(stmt, 4);
        gint64 size = sqlite3_column_int64(stmt, 1);
        if (key == NULL)
            continue;

        if (current == NULL || g_strcmp0(current_key, key) != 0 ||
            g_strcmp0(current_platform, platform_value) != 0) {
            flush_dup_group(groups, current);
            g_free(current_key);
            g_free(current_platform);
            current_key = g_strdup(key);
            current_platform = g_strdup(platform_value);
            current_size = size;
            current = g_new0(RhDupGroup, 1);
            current->kind = g_strdup(media ? "media" : "rom");
            current->key = g_strdup(key);
            current->size = size;
            current->members = g_ptr_array_new_with_free_func(
                rh_dup_member_free_func);
        } else if (size > current_size) {
            /* 去头后内容相同但文件大小可能差 16/512 字节；显示最大值。 */
            current_size = size;
            current->size = size;
        }
        g_ptr_array_add(current->members, read_dup_member(stmt, media));
    }

    flush_dup_group(groups, current);
    g_free(current_key);
    g_free(current_platform);

    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    sqlite3_finalize(stmt);
    return groups;
}

GPtrArray *store_roms_dup_groups(RhStore *store, const char *platform,
                                 RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    const char *sql =
        "SELECT COALESCE(NULLIF(r.canon_sha1,''), r.sha1), r.size,"
        " g.id, g.name, g.platform, g.dir_path, r.filename,"
        " r.filename_raw, g.dir_path_raw, r.sha1, r.canon_sha1"
        " FROM roms r JOIN games g ON g.id = r.game_id"
        " WHERE r.size IS NOT NULL"
        "   AND COALESCE(NULLIF(r.canon_sha1,''), NULLIF(r.sha1,'')) IS NOT NULL"
        "   AND (?1 IS NULL OR g.platform = ?1)"
        " ORDER BY g.platform, 1, g.dir_path, r.filename;";
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return g_ptr_array_new_with_free_func(rh_dup_group_free_func);
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    GPtrArray *groups = g_ptr_array_new_with_free_func(rh_dup_group_free_func);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return groups;
    }
    bind_text(stmt, 1, platform);

    gchar *current_key = NULL;
    gchar *current_platform = NULL;
    gint64 current_size = 0;
    RhDupGroup *current = NULL;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const gchar *key = (const gchar *)sqlite3_column_text(stmt, 0);
        const gchar *platform_value =
            (const gchar *)sqlite3_column_text(stmt, 4);
        gint64 size = sqlite3_column_int64(stmt, 1);
        if (key == NULL)
            continue;
        if (current == NULL || g_strcmp0(current_key, key) != 0 ||
            g_strcmp0(current_platform, platform_value) != 0) {
            flush_dup_group(groups, current);
            g_free(current_key);
            g_free(current_platform);
            current_key = g_strdup(key);
            current_platform = g_strdup(platform_value);
            current_size = size;
            current = g_new0(RhDupGroup, 1);
            current->kind = g_strdup("rom");
            current->key = g_strdup(key);
            current->size = size;
            current->members = g_ptr_array_new_with_free_func(
                rh_dup_member_free_func);
        } else if (size > current_size) {
            current_size = size;
            current->size = size;
        }
        g_ptr_array_add(current->members, read_dup_member(stmt, FALSE));
    }
    flush_dup_group(groups, current);
    g_free(current_key);
    g_free(current_platform);
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    sqlite3_finalize(stmt);
    return groups;
}

GPtrArray *store_media_dup_groups(RhStore *store, const char *platform,
                                  RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    const char *sql =
        "SELECT m.sha1, m.size, g.id, g.name, g.platform, g.dir_path,"
        " m.filename, m.filename_raw, g.dir_path_raw, m.kind, m.sha1"
        " FROM media m JOIN games g ON g.id = m.game_id"
        " WHERE m.size IS NOT NULL AND NULLIF(m.sha1,'') IS NOT NULL"
        "   AND (?1 IS NULL OR g.platform = ?1)"
        " ORDER BY g.platform, 1, g.dir_path, m.filename;";
    return dup_groups_query(store, sql, platform, TRUE, out_err);
}

static GPtrArray *missing_hash_query(RhStore *store, const char *sql,
                                     const char *platform, gboolean media,
                                     RhErr *out_err)
{
    GPtrArray *items = g_ptr_array_new_with_free_func(rh_dup_member_free_func);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return items;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return items;
    }
    bind_text(stmt, 1, platform);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhDupMember *member = rh_dup_member_new();
        member->size = sqlite3_column_int64(stmt, 0);
        member->game_id = column_str(stmt, 1);
        member->game_name = column_str(stmt, 2);
        member->platform = column_str(stmt, 3);
        member->dir_path = column_str(stmt, 4);
        member->filename = column_str(stmt, 5);
        member->filename_raw = column_bytes(stmt, 6);
        member->dir_path_raw = column_bytes(stmt, 7);
        if (media)
            member->kind = column_str(stmt, 8);
        g_ptr_array_add(items, member);
    }
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    sqlite3_finalize(stmt);
    return items;
}

GPtrArray *store_roms_missing_hash(RhStore *store, const char *platform,
                                   RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    const char *sql =
        "SELECT r.size, g.id, g.name, g.platform, g.dir_path, r.filename,"
        " r.filename_raw, g.dir_path_raw, r.sha1"
        " FROM roms r JOIN games g ON g.id = r.game_id"
        " WHERE (r.sha1 IS NULL OR r.canon_sha1 IS NULL)"
        "   AND (?1 IS NULL OR g.platform = ?1)"
        " ORDER BY g.dir_path, r.filename;";
    return missing_hash_query(store, sql, platform, FALSE, out_err);
}

GPtrArray *store_media_missing_hash(RhStore *store, const char *platform,
                                    RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    const char *sql =
        "SELECT m.size, g.id, g.name, g.platform, g.dir_path, m.filename,"
        " m.filename_raw, g.dir_path_raw, m.kind"
        " FROM media m JOIN games g ON g.id = m.game_id"
        " WHERE m.sha1 IS NULL"
        "   AND (?1 IS NULL OR g.platform = ?1)"
        " ORDER BY g.dir_path, m.filename;";
    return missing_hash_query(store, sql, platform, TRUE, out_err);
}

GPtrArray *store_roms_by_hash(RhStore *store, const char *platform,
                              const char *hash, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *items = g_ptr_array_new_with_free_func(rh_dup_member_free_func);
    if (store == NULL || hash == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return items;
    }

    const char *sql =
        "SELECT COALESCE(NULLIF(r.canon_sha1,''), r.sha1), r.size,"
        " g.id, g.name, g.platform, g.dir_path, r.filename,"
        " r.filename_raw, g.dir_path_raw, r.sha1, r.canon_sha1"
        " FROM roms r JOIN games g ON g.id = r.game_id"
        " WHERE (r.sha1 = ?1 OR r.canon_sha1 = ?1)"
        "   AND (?2 IS NULL OR g.platform = ?2)"
        " ORDER BY g.dir_path, r.filename;";

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return items;
    }
    bind_text(stmt, 1, hash);
    bind_text(stmt, 2, platform);

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        g_ptr_array_add(items, read_dup_member(stmt, FALSE));
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    sqlite3_finalize(stmt);
    return items;
}

RhErr store_rom_set_hashes(RhStore *store, const char *game_id,
                           const char *filename, gint64 size,
                           const char *crc32, const char *sha1,
                           const char *canon_sha1, const char *canon_crc32,
                           gint64 canon_size)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || filename == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE roms SET"
                  " size = CASE WHEN ?1 < 0 THEN size ELSE ?1 END,"
                  " crc32 = COALESCE(?2, crc32),"
                  " sha1 = COALESCE(?3, sha1),"
                  " canon_sha1 = COALESCE(?4, canon_sha1),"
                  " canon_crc32 = COALESCE(?7, canon_crc32),"
                  " canon_size = COALESCE(?8, canon_size)"
                  " WHERE game_id = ?5 AND filename = ?6;",
                  &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, size);
    bind_text(stmt, 2, crc32);
    bind_text(stmt, 3, sha1);
    bind_text(stmt, 4, canon_sha1);
    bind_text(stmt, 5, game_id);
    bind_text(stmt, 6, filename);
    bind_text(stmt, 7, canon_crc32);
    if (canon_size > 0)
        sqlite3_bind_int64(stmt, 8, canon_size);
    else
        sqlite3_bind_null(stmt, 8);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    if (err == RH_OK && sqlite3_changes(store->db) == 0)
        err = RH_ERR_NOT_FOUND;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_media_set_hash(RhStore *store, const char *game_id,
                           const char *kind, const char *filename, gint64 size,
                           const char *crc32, const char *sha1)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || kind == NULL || filename == NULL)
        return RH_ERR_INVALID;
    if (!rh_media_kind_valid(kind))
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE media SET"
                  " size = CASE WHEN ?1 < 0 THEN size ELSE ?1 END,"
                  " crc32 = COALESCE(?2, crc32),"
                  " sha1 = COALESCE(?3, sha1)"
                  " WHERE game_id = ?4 AND kind = ?5 AND filename = ?6;",
                  &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, size);
    bind_text(stmt, 2, crc32);
    bind_text(stmt, 3, sha1);
    bind_text(stmt, 4, game_id);
    bind_text(stmt, 5, kind);
    bind_text(stmt, 6, filename);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    if (err == RH_OK && sqlite3_changes(store->db) == 0)
        err = RH_ERR_NOT_FOUND;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_delete_file_row_keep_game(RhStore *store, const char *game_id,
                                      const char *filename, const char *kind)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || filename == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  kind == NULL
                      ? "DELETE FROM roms WHERE game_id = ? AND filename = ?;"
                      : "DELETE FROM media WHERE game_id = ? AND filename = ?"
                        " AND kind = ?;",
                  &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, game_id);
    bind_text(stmt, 2, filename);
    if (kind != NULL)
        bind_text(stmt, 3, kind);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

/* ===========================================================================
 * 库内回收库
 * ========================================================================= */

void rh_trash_item_free(RhTrashItem *item)
{
    if (item == NULL)
        return;
    g_free(item->id);
    g_free(item->kind);
    g_free(item->game_id);
    g_free(item->game_name);
    g_free(item->platform);
    g_free(item->dir_path);
    g_free(item->filename);
    g_free(item->media_kind);
    g_free(item->trash_rel);
    g_free(item->deleted_at);
    g_free(item);
}

void rh_trash_item_free_func(gpointer data)
{
    rh_trash_item_free(data);
}

#define RH_TRASH_SELECT \
    "SELECT t.id, t.kind, t.game_id, t.game_name, t.platform, t.dir_path," \
    " t.filename, t.media_kind, t.trash_rel, t.deleted_at, t.size," \
    " EXISTS(SELECT 1 FROM trash_games g WHERE g.trash_id = t.id)" \
    " FROM trash t"

static RhTrashItem *trash_item_from_stmt(sqlite3_stmt *stmt)
{
    RhTrashItem *item = g_new0(RhTrashItem, 1);
    item->id = g_strdup((const char *)sqlite3_column_text(stmt, 0));
    item->kind = g_strdup((const char *)sqlite3_column_text(stmt, 1));
    item->game_id = g_strdup((const char *)sqlite3_column_text(stmt, 2));
    item->game_name = g_strdup((const char *)sqlite3_column_text(stmt, 3));
    item->platform = g_strdup((const char *)sqlite3_column_text(stmt, 4));
    item->dir_path = g_strdup((const char *)sqlite3_column_text(stmt, 5));
    item->filename = g_strdup((const char *)sqlite3_column_text(stmt, 6));
    item->media_kind = g_strdup((const char *)sqlite3_column_text(stmt, 7));
    item->trash_rel = g_strdup((const char *)sqlite3_column_text(stmt, 8));
    item->deleted_at = g_strdup((const char *)sqlite3_column_text(stmt, 9));
    item->size = sqlite3_column_int64(stmt, 10);
    item->has_game_snapshot = sqlite3_column_int(stmt, 11) != 0;
    return item;
}

GPtrArray *store_trash_list(RhStore *store, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *items = g_ptr_array_new_with_free_func(rh_trash_item_free_func);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return items;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        RH_TRASH_SELECT " ORDER BY t.deleted_at DESC, t.id DESC;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return items;
    }

    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
        g_ptr_array_add(items, trash_item_from_stmt(stmt));
    if (rc != SQLITE_DONE) {
        g_ptr_array_set_size(items, 0);
        if (out_err != NULL)
            *out_err = RH_ERR_DB;
    }
    sqlite3_finalize(stmt);
    return items;
}

RhErr store_trash_get(RhStore *store, const char *id, RhTrashItem **out)
{
    if (out != NULL)
        *out = NULL;
    if (store == NULL || id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, RH_TRASH_SELECT " WHERE t.id = ?;", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, id);

    if (sqlite3_step(stmt) == SQLITE_ROW && out != NULL)
        *out = trash_item_from_stmt(stmt);
    sqlite3_finalize(stmt);
    return RH_OK;
}

RhErr store_trash_meta_insert(RhStore *store, const RhTrashItem *item)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (item == NULL || item->id == NULL || item->kind == NULL
        || item->game_id == NULL || item->dir_path == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "INSERT INTO trash (id, kind, game_id, game_name, platform,"
                  " dir_path, filename, media_kind, size, trash_rel, deleted_at)"
                  " VALUES (?,?,?,?,?,?,?,?,?,?,?);", &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, item->id);
    bind_text(stmt, 2, item->kind);
    bind_text(stmt, 3, item->game_id);
    bind_text(stmt, 4, item->game_name);
    bind_text(stmt, 5, item->platform);
    bind_text(stmt, 6, item->dir_path);
    bind_text(stmt, 7, item->filename);
    bind_text(stmt, 8, item->media_kind);
    sqlite3_bind_int64(stmt, 9, item->size);
    bind_text(stmt, 10, item->trash_rel);
    bind_text(stmt, 11, item->deleted_at);

    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_trash_snapshot_game(RhStore *store, const char *trash_id,
                                const char *game_id)
{
    if (store == NULL || trash_id == NULL || game_id == NULL)
        return RH_ERR_INVALID;

    const char *sql[] = {
        "INSERT INTO trash_games SELECT ?, id, platform, name, game_main_name,"
        " dir_path, dir_path_raw, developer, publisher, year, genre, players,"
        " rating, region, description, is_multi_disc, is_arcade, rom_format,"
        " rom_status, dat_source, patch_type, created_at, updated_at"
        " FROM games WHERE id = ?;",

        "INSERT INTO trash_roms SELECT ?, filename, filename_raw, disc_no, size,"
        " crc32, md5, sha1, canon_sha1, dat_id, dat_name, sort, canon_crc32,"
        " canon_size FROM roms WHERE game_id = ?;",

        "INSERT INTO trash_media SELECT ?, kind, filename, filename_raw, size,"
        " crc32, sha1, sort FROM media WHERE game_id = ?;",

        "INSERT INTO trash_tags SELECT ?, t.name FROM tags t"
        " JOIN game_tags gt ON gt.tag_id = t.id WHERE gt.game_id = ?;"
    };
    for (size_t i = 0; i < G_N_ELEMENTS(sql); i++) {
        sqlite3_stmt *stmt = NULL;
        RhErr err = prepare(store->db, sql[i], &stmt);
        if (err != RH_OK)
            return err;
        bind_text(stmt, 1, trash_id);
        bind_text(stmt, 2, game_id);
        err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
        sqlite3_finalize(stmt);
        if (err != RH_OK)
            return err;
    }
    return RH_OK;
}

RhErr store_trash_snapshot_rom(RhStore *store, const char *trash_id,
                               const char *game_id, const char *filename)
{
    if (store == NULL || trash_id == NULL || game_id == NULL || filename == NULL)
        return RH_ERR_INVALID;
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO trash_roms SELECT ?, filename, filename_raw,"
                        " disc_no, size, crc32, md5, sha1, canon_sha1, dat_id,"
                        " dat_name, sort, canon_crc32, canon_size FROM roms"
                        " WHERE game_id = ? AND filename = ?;", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, trash_id);
    bind_text(stmt, 2, game_id);
    bind_text(stmt, 3, filename);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_trash_snapshot_media(RhStore *store, const char *trash_id,
                                 const char *game_id, const char *kind,
                                 const char *filename)
{
    if (store == NULL || trash_id == NULL || game_id == NULL
        || kind == NULL || filename == NULL)
        return RH_ERR_INVALID;
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO trash_media SELECT ?, kind, filename,"
                        " filename_raw, size, crc32, sha1, sort FROM media"
                        " WHERE game_id = ? AND kind = ? AND filename = ?;",
                        &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, trash_id);
    bind_text(stmt, 2, game_id);
    bind_text(stmt, 3, kind);
    bind_text(stmt, 4, filename);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_trash_snapshot_tags(RhStore *store, const char *trash_id,
                                const char *game_id)
{
    if (store == NULL || trash_id == NULL || game_id == NULL)
        return RH_ERR_INVALID;
    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "INSERT INTO trash_tags SELECT ?, t.name FROM tags t"
                        " JOIN game_tags gt ON gt.tag_id = t.id"
                        " WHERE gt.game_id = ?;", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, trash_id);
    bind_text(stmt, 2, game_id);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_game_total_size(RhStore *store, const char *game_id, gint64 *out)
{
    if (out != NULL)
        *out = 0;
    if (store == NULL || game_id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT COALESCE((SELECT SUM(size) FROM roms"
                        " WHERE game_id = ?1), 0) +"
                        " COALESCE((SELECT SUM(size) FROM media"
                        " WHERE game_id = ?1), 0);", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, game_id);
    if (sqlite3_step(stmt) == SQLITE_ROW && out != NULL)
        *out = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return RH_OK;
}

gboolean store_game_has_files(RhStore *store, const char *game_id)
{
    if (store == NULL || game_id == NULL)
        return FALSE;
    sqlite3_stmt *stmt = NULL;
    if (prepare(store->db,
                "SELECT EXISTS(SELECT 1 FROM roms WHERE game_id = ?1)"
                " OR EXISTS(SELECT 1 FROM media WHERE game_id = ?1);",
                &stmt) != RH_OK)
        return FALSE;
    bind_text(stmt, 1, game_id);
    gboolean found = FALSE;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        found = sqlite3_column_int(stmt, 0) != 0;
    sqlite3_finalize(stmt);
    return found;
}

int store_game_file_count(RhStore *store, const char *game_id)
{
    if (store == NULL || game_id == NULL)
        return 0;
    sqlite3_stmt *stmt = NULL;
    if (prepare(store->db,
                "SELECT (SELECT COUNT(*) FROM roms WHERE game_id = ?1)"
                " + (SELECT COUNT(*) FROM media WHERE game_id = ?1);",
                &stmt) != RH_OK)
        return 0;
    bind_text(stmt, 1, game_id);
    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return count;
}

RhErr store_trash_restore_rows(RhStore *store, const char *trash_id,
                               const char *game_id,
                               const char *rom_name_override,
                               const char *media_name_override)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (trash_id == NULL || game_id == NULL)
        return RH_ERR_INVALID;

    const char *statements[] = {
        /* 1. 游戏行（仅在快照存在时；不存在时是空操作） */
        "INSERT OR IGNORE INTO games (id, platform, name, game_main_name, dir_path,"
        " dir_path_raw, developer, publisher, year, genre, players, rating,"
        " region, description, is_multi_disc, is_arcade, rom_format, rom_status,"
        " dat_source, patch_type, created_at, updated_at)"
        " SELECT id, platform, name, game_main_name, dir_path, dir_path_raw,"
        " developer, publisher, year, genre, players, rating, region,"
        " description, is_multi_disc, is_arcade, rom_format, rom_status,"
        " dat_source, patch_type, created_at, updated_at"
        " FROM trash_games WHERE trash_id = ?1;",

        /* 2. ROM 行；?2 非空时用新文件名（同名冲突下的还原） */
        "INSERT OR IGNORE INTO roms (game_id, filename, filename_raw, disc_no, size,"
        " crc32, md5, sha1, canon_sha1, dat_id, dat_name, sort, canon_crc32,"
        " canon_size)"
        " SELECT ?3, COALESCE(?2, filename), filename_raw, disc_no, size,"
        " crc32, md5, sha1, canon_sha1, dat_id, dat_name, sort, canon_crc32,"
        " canon_size"
        " FROM trash_roms WHERE trash_id = ?1;",

        /* 3. 媒体行 */
        "INSERT OR IGNORE INTO media (game_id, kind, filename, filename_raw, size, crc32,"
        " sha1, sort) SELECT ?3, kind, COALESCE(?2, filename), filename_raw,"
        " size, crc32, sha1, sort FROM trash_media WHERE trash_id = ?1;",

        /* 4. 标签 */
        "INSERT OR IGNORE INTO tags (name) SELECT name FROM trash_tags"
        " WHERE trash_id = ?1;",
        "INSERT OR IGNORE INTO game_tags (game_id, tag_id)"
        " SELECT ?3, t.id FROM tags t JOIN trash_tags tt ON tt.name = t.name"
        " WHERE tt.trash_id = ?1;"
    };

    for (size_t i = 0; i < G_N_ELEMENTS(statements); i++) {
        sqlite3_stmt *stmt = NULL;
        err = prepare(store->db, statements[i], &stmt);
        if (err != RH_OK)
            return err;
        bind_text(stmt, 1, trash_id);
        if (i == 1 || i == 2)
            bind_text(stmt, 2, i == 1 ? rom_name_override : media_name_override);
        bind_text(stmt, 3, game_id);
        err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
        sqlite3_finalize(stmt);
        if (err != RH_OK)
            return err;
    }
    return RH_OK;
}

/* 还原孤立文件条目（游戏记录已被删掉）时补一条最小游戏记录，避免外键失败。 */
RhErr store_trash_ensure_game(RhStore *store, const char *game_id,
                              const char *platform, const char *name,
                              const char *dir_path)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (game_id == NULL || dir_path == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "INSERT OR IGNORE INTO games (id, platform, name, dir_path,"
                  " rom_format, rom_status, patch_type, created_at, updated_at)"
                  " VALUES (?1, ?2, ?3, ?4, 'raw', 'unknown', '',"
                  " strftime('%Y-%m-%dT%H:%M:%SZ','now'),"
                  " strftime('%Y-%m-%dT%H:%M:%SZ','now'));", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, game_id);
    bind_text(stmt, 2, platform != NULL ? platform : "");
    bind_text(stmt, 3, name != NULL && *name != '\0' ? name : dir_path);
    bind_text(stmt, 4, dir_path);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

RhErr store_trash_delete_rows(RhStore *store, const char *id)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db, "DELETE FROM trash WHERE id = ?;", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, id);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

/* ===========================================================================
 * 库统计
 * ========================================================================= */

RhErr store_stats(RhStore *store, RhLibStats *out, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL || out == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return RH_ERR_INVALID;
    }
    memset(out, 0, sizeof *out);

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT"
                        " (SELECT COUNT(*) FROM games),"
                        " (SELECT COUNT(*) FROM roms),"
                        " (SELECT COUNT(*) FROM media),"
                        " (SELECT COALESCE(SUM(size),0) FROM roms),"
                        " (SELECT COALESCE(SUM(size),0) FROM media),"
                        " (SELECT COUNT(*) FROM games WHERE is_multi_disc = 1),"
                        " (SELECT COUNT(*) FROM games WHERE is_arcade = 1),"
                        " (SELECT COUNT(*) FROM games WHERE patch_type <> ''),"
                        " (SELECT COUNT(*) FROM games WHERE dat_source IS NOT NULL),"
                        " (SELECT COUNT(*) FROM games g"
                        "   WHERE NOT EXISTS (SELECT 1 FROM roms r WHERE r.game_id = g.id));",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return err;
    }

    if (sqlite3_step(stmt) == SQLITE_ROW) {
        out->games = sqlite3_column_int64(stmt, 0);
        out->roms = sqlite3_column_int64(stmt, 1);
        out->media = sqlite3_column_int64(stmt, 2);
        out->rom_bytes = sqlite3_column_int64(stmt, 3);
        out->media_bytes = sqlite3_column_int64(stmt, 4);
        out->multi_disc = sqlite3_column_int64(stmt, 5);
        out->arcade = sqlite3_column_int64(stmt, 6);
        out->with_patch = sqlite3_column_int64(stmt, 7);
        out->dat_matched = sqlite3_column_int64(stmt, 8);
        out->missing_rom = sqlite3_column_int64(stmt, 9);
        err = RH_OK;
    } else {
        err = RH_ERR_DB;
    }

    sqlite3_finalize(stmt);
    if (out_err != NULL)
        *out_err = err;
    return err;
}

void rh_platform_stats_free(RhPlatformStats *stats)
{
    if (stats == NULL)
        return;
    g_free(stats->platform);
    g_free(stats);
}

GPtrArray *store_stats_by_platform(RhStore *store, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *list = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_platform_stats_free);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return list;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT g.platform, COUNT(*),"
                        " (SELECT COUNT(*) FROM roms r"
                        "   JOIN games g2 ON g2.id = r.game_id"
                        "   WHERE g2.platform = g.platform),"
                        " (SELECT COALESCE(SUM(r.size),0) FROM roms r"
                        "   JOIN games g2 ON g2.id = r.game_id"
                        "   WHERE g2.platform = g.platform)"
                        " FROM games g GROUP BY g.platform ORDER BY g.platform;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return list;
    }

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhPlatformStats *stats = g_new0(RhPlatformStats, 1);
        stats->platform = column_str(stmt, 0);
        stats->games = sqlite3_column_int64(stmt, 1);
        stats->roms = sqlite3_column_int64(stmt, 2);
        stats->rom_bytes = sqlite3_column_int64(stmt, 3);
        g_ptr_array_add(list, stats);
    }
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;

    sqlite3_finalize(stmt);
    return list;
}

/* ===========================================================================
 * 作业
 * ========================================================================= */

RhErr store_job_create(RhStore *store, const char *kind, int total, gint64 *out_id)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (kind == NULL || out_id == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "INSERT INTO jobs (kind, state, total, done, created_at)"
                  " VALUES (?, 'running', ?, 0, strftime('%Y-%m-%dT%H:%M:%SZ','now'));",
                  &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, kind);
    sqlite3_bind_int(stmt, 2, total);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);

    if (err == RH_OK)
        *out_id = sqlite3_last_insert_rowid(store->db);
    return err;
}

RhErr store_job_progress(RhStore *store, gint64 job_id, int done)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;

    sqlite3_stmt *stmt = NULL;
    if ((err = prepare(store->db, "UPDATE jobs SET done = ? WHERE id = ?;", &stmt)) != RH_OK)
        return err;

    sqlite3_bind_int(stmt, 1, done);
    sqlite3_bind_int64(stmt, 2, job_id);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

RhErr store_job_finish(RhStore *store, gint64 job_id, const char *error)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE jobs SET state = ?, error = ?,"
                  " finished_at = strftime('%Y-%m-%dT%H:%M:%SZ','now')"
                  " WHERE id = ?;",
                  &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, error == NULL ? "done" : "failed");
    bind_text(stmt, 2, error);
    sqlite3_bind_int64(stmt, 3, job_id);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

RhErr store_job_item_set(RhStore *store, gint64 job_id, int seq,
                         const char *src, const char *action,
                         const char *platform, const char *target_id,
                         const char *state, const char *message)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (src == NULL || state == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "INSERT INTO job_items (job_id, seq, src, action, platform,"
                  " target_id, state, message)"
                  " VALUES (?,?,?,?,?,?,?,?)"
                  " ON CONFLICT(job_id, seq) DO UPDATE SET"
                  "  src = excluded.src, action = excluded.action,"
                  "  platform = excluded.platform, target_id = excluded.target_id,"
                  "  state = excluded.state, message = excluded.message;",
                  &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, job_id);
    sqlite3_bind_int(stmt, 2, seq);
    bind_text(stmt, 3, src);
    bind_text(stmt, 4, action);
    bind_text(stmt, 5, platform);
    bind_text(stmt, 6, target_id);
    bind_text(stmt, 7, state);
    bind_text(stmt, 8, message);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

RhErr store_job_item_state(RhStore *store, gint64 job_id, const char *src,
                           const char *platform, gchar **out_state)
{
    if (out_state != NULL)
        *out_state = NULL;
    if (store == NULL || src == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT state FROM job_items"
                        " WHERE job_id = ? AND src = ?"
                        "   AND COALESCE(platform, '') = COALESCE(?, '')"
                        " ORDER BY seq DESC LIMIT 1;",
                        &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, job_id);
    bind_text(stmt, 2, src);
    bind_text(stmt, 3, platform);
    if (sqlite3_step(stmt) == SQLITE_ROW && out_state != NULL)
        *out_state = column_str(stmt, 0);
    sqlite3_finalize(stmt);
    return RH_OK;
}

RhErr store_job_item_state_seq(RhStore *store, gint64 job_id, int seq,
                               const char *src, gchar **out_state)
{
    if (out_state != NULL)
        *out_state = NULL;
    if (store == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT state FROM job_items"
                        " WHERE job_id = ? AND seq = ?"
                        "   AND COALESCE(src, '') = COALESCE(?, '')"
                        " ORDER BY rowid DESC LIMIT 1;",
                        &stmt);
    if (err != RH_OK)
        return err;

    sqlite3_bind_int64(stmt, 1, job_id);
    sqlite3_bind_int(stmt, 2, seq);
    bind_text(stmt, 3, src);
    if (sqlite3_step(stmt) == SQLITE_ROW && out_state != NULL)
        *out_state = column_str(stmt, 0);
    sqlite3_finalize(stmt);
    return RH_OK;
}

void rh_job_item_free(RhJobItem *item)
{
    if (item == NULL)
        return;
    g_free(item->src);
    g_free(item->state);
    g_free(item->message);
    g_free(item);
}

GPtrArray *store_job_items_list(RhStore *store, gint64 job_id, RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    GPtrArray *items = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_job_item_free);
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return items;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT seq, src, state, message FROM job_items"
                        " WHERE job_id = ? ORDER BY seq ASC;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return items;
    }

    sqlite3_bind_int64(stmt, 1, job_id);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        RhJobItem *item = g_new0(RhJobItem, 1);
        item->seq = sqlite3_column_int(stmt, 0);
        item->src = column_str(stmt, 1);
        item->state = column_str(stmt, 2);
        item->message = column_str(stmt, 3);
        g_ptr_array_add(items, item);
    }
    sqlite3_finalize(stmt);
    return items;
}

RhErr store_job_set_state(RhStore *store, gint64 job_id, const char *state)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (state == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db, "UPDATE jobs SET state = ? WHERE id = ?;", &stmt);
    if (err != RH_OK)
        return err;
    bind_text(stmt, 1, state);
    sqlite3_bind_int64(stmt, 2, job_id);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? RH_OK : RH_ERR_DB;
}

void rh_job_info_free(RhJobInfo *info)
{
    if (info == NULL)
        return;
    g_free(info->kind);
    g_free(info->state);
    g_free(info->created_at);
    g_free(info);
}

GPtrArray *store_job_list_unfinished(RhStore *store, RhErr *out_err)
{
    GPtrArray *jobs = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_job_info_free);
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return jobs;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT id, kind, state, total, done, created_at"
                        " FROM jobs WHERE state NOT IN ('done', 'failed')"
                        " ORDER BY id;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return jobs;
    }

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhJobInfo *info = g_new0(RhJobInfo, 1);
        info->id = sqlite3_column_int64(stmt, 0);
        info->kind = column_str(stmt, 1);
        info->state = column_str(stmt, 2);
        info->total = sqlite3_column_int(stmt, 3);
        info->done = sqlite3_column_int(stmt, 4);
        info->created_at = column_str(stmt, 5);
        g_ptr_array_add(jobs, info);
    }
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    return jobs;
}

RhErr store_dat_begin(RhStore *store, const char *platform, const char *path,
                      const char *name, const char *version,
                      const char *encoding, gint64 *out_id)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (platform == NULL || path == NULL || out_id == NULL)
        return RH_ERR_INVALID;

    /* 文件自身哈希不在这里算：它由 dat.c 在解析时顺带产出，
     * store_dat_finish 回填，避免为了哈希再整份读一次 DAT。 */

    /* 同一 (platform, path) 重复导入 = 替换：先清旧索引，再刷新元数据。 */
    sqlite3_stmt *select = NULL;
    err = prepare(store->db, "SELECT id FROM dats WHERE platform = ? AND path = ?;",
                  &select);
    if (err != RH_OK)
        return err;

    bind_text(select, 1, platform);
    bind_text(select, 2, path);
    gboolean found = sqlite3_step(select) == SQLITE_ROW;
    gint64 dat_id = found ? sqlite3_column_int64(select, 0) : 0;
    sqlite3_finalize(select);

    sqlite3_stmt *stmt = NULL;
    if (found) {
        err = prepare(store->db,
                      "DELETE FROM dat_entries WHERE dat_id = ?;", &stmt);
        if (err == RH_OK) {
            sqlite3_bind_int64(stmt, 1, dat_id);
            err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
            sqlite3_finalize(stmt);
            stmt = NULL;
        }
        if (err == RH_OK)
            err = prepare(store->db,
                          "UPDATE dats SET name = ?, version = ?, encoding = ?,"
                          " imported_at = strftime('%Y-%m-%dT%H:%M:%SZ','now'),"
                          " entry_count = 0, skipped = 0 WHERE id = ?;",
                          &stmt);
        if (err == RH_OK) {
            bind_text(stmt, 1, name);
            bind_text(stmt, 2, version);
            bind_text(stmt, 3, encoding);
            sqlite3_bind_int64(stmt, 4, dat_id);
            err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
            sqlite3_finalize(stmt);
            stmt = NULL;
        }
    } else {
        err = prepare(store->db,
                      "INSERT INTO dats (platform, path, name, version, encoding,"
                      " imported_at, entry_count, skipped)"
                      " VALUES (?,?,?,?,?, strftime('%Y-%m-%dT%H:%M:%SZ','now'), 0, 0);",
                      &stmt);
        if (err == RH_OK) {
            bind_text(stmt, 1, platform);
            bind_text(stmt, 2, path);
            bind_text(stmt, 3, name);
            bind_text(stmt, 4, version);
            bind_text(stmt, 5, encoding);
            err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
            sqlite3_finalize(stmt);
            stmt = NULL;
            if (err == RH_OK)
                dat_id = sqlite3_last_insert_rowid(store->db);
        }
    }

    if (err == RH_OK)
        *out_id = dat_id;
    return err;
}

RhErr store_dat_entries_add(RhStore *store, gint64 dat_id, const GPtrArray *entries)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (dat_id <= 0 || entries == NULL)
        return RH_ERR_INVALID;

    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "INSERT OR IGNORE INTO dat_entries"
                  " (dat_id, entry_type, game_name, rom_name, status, cloneof, romof,"
                  "  merge_name, size, crc32, md5, sha1)"
                  " VALUES (?,?,?,?,?,?,?,?,?,?,?,?);",
                  &stmt);

    for (guint i = 0; err == RH_OK && i < entries->len; i++) {
        const RhDatEntry *entry = g_ptr_array_index(entries, i);
        if (entry == NULL || entry->rom_name == NULL) {
            err = RH_ERR_INVALID;
            break;
        }

        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, dat_id);
        bind_text(stmt, 2, entry->entry_type);
        bind_text(stmt, 3, entry->game_name != NULL ? entry->game_name : "");
        bind_text(stmt, 4, entry->rom_name);
        bind_text(stmt, 5, entry->status);
        bind_text(stmt, 6, entry->cloneof);
        bind_text(stmt, 7, entry->romof);
        bind_text(stmt, 8, entry->merge_name);
        if (entry->has_size)
            sqlite3_bind_int64(stmt, 9, entry->size);
        else
            sqlite3_bind_null(stmt, 9);
        bind_text(stmt, 10, entry->crc32);
        bind_text(stmt, 11, entry->md5);
        bind_text(stmt, 12, entry->sha1);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            g_log(RH_STORE_DOMAIN, G_LOG_LEVEL_WARNING, "写 dat_entries 失败: %s",
                  sqlite3_errmsg(store->db));
            err = RH_ERR_DB;
        }
    }

    sqlite3_finalize(stmt);

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_dat_finish(RhStore *store, gint64 dat_id, const char *name,
                       const char *version, const char *file_sha1,
                       gint64 skipped, gint64 *out_count)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (dat_id <= 0)
        return RH_ERR_INVALID;

    sqlite3_stmt *count = NULL;
    err = prepare(store->db,
                  "SELECT COUNT(*) FROM dat_entries WHERE dat_id = ?;", &count);
    if (err != RH_OK)
        return err;
    sqlite3_bind_int64(count, 1, dat_id);
    gint64 total = 0;
    if (sqlite3_step(count) == SQLITE_ROW)
        total = sqlite3_column_int64(count, 0);
    else
        err = RH_ERR_DB;
    sqlite3_finalize(count);
    if (err != RH_OK)
        return err;

    sqlite3_stmt *stmt = NULL;
    err = prepare(store->db,
                  "UPDATE dats SET entry_count = ?, skipped = ?,"
                  " name = COALESCE(?, name), version = COALESCE(?, version),"
                  " file_sha1 = COALESCE(?, file_sha1)"
                  " WHERE id = ?;",
                  &stmt);
    if (err != RH_OK)
        return err;
    sqlite3_bind_int64(stmt, 1, total);
    sqlite3_bind_int64(stmt, 2, skipped);
    bind_text(stmt, 3, name);
    bind_text(stmt, 4, version);
    bind_text(stmt, 5, file_sha1);
    sqlite3_bind_int64(stmt, 6, dat_id);
    err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
    sqlite3_finalize(stmt);

    if (err == RH_OK && out_count != NULL)
        *out_count = total;
    return err;
}

RhErr store_dat_abort(RhStore *store, gint64 dat_id)
{
    RhErr err = ensure_writable(store);
    if (err != RH_OK)
        return err;
    if (dat_id <= 0)
        return RH_ERR_INVALID;

    /* 取消导入时不能留下半条 DAT。已匹配到该 DAT 的 ROM 解除引用，
     * 否则外键会阻止删除（旧数据虽被替换，但引用关系不能悬空）。 */
    gboolean own_tx = !store->in_tx;
    if (own_tx && (err = store_begin(store)) != RH_OK)
        return err;

    sqlite3_stmt *unlink = NULL;
    err = prepare(store->db, "UPDATE roms SET dat_id = NULL WHERE dat_id = ?;",
                  &unlink);
    if (err == RH_OK) {
        sqlite3_bind_int64(unlink, 1, dat_id);
        err = sqlite3_step(unlink) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
        sqlite3_finalize(unlink);
    }

    sqlite3_stmt *stmt = NULL;
    if (err == RH_OK)
        err = prepare(store->db, "DELETE FROM dats WHERE id = ?;", &stmt);
    if (err == RH_OK) {
        sqlite3_bind_int64(stmt, 1, dat_id);
        err = sqlite3_step(stmt) == SQLITE_DONE ? RH_OK : RH_ERR_DB;
        sqlite3_finalize(stmt);
    }

    if (own_tx) {
        if (err == RH_OK)
            err = store_commit(store);
        else
            store_rollback(store);
    }
    return err;
}

RhErr store_dat_count(RhStore *store, gint64 *out)
{
    if (out == NULL)
        return RH_ERR_INVALID;
    *out = 0;
    if (store == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, "SELECT COUNT(*) FROM dats;", &stmt);
    if (err != RH_OK)
        return err;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        *out = sqlite3_column_int64(stmt, 0);
    else
        err = RH_ERR_DB;
    sqlite3_finalize(stmt);
    return err;
}

void rh_dat_info_free(RhDatInfo *info)
{
    if (info == NULL)
        return;
    g_free(info->platform);
    g_free(info->path);
    g_free(info->name);
    g_free(info->version);
    g_free(info->encoding);
    g_free(info->imported_at);
    g_free(info->file_sha1);
    g_free(info);
}

GPtrArray *store_dat_list(RhStore *store, RhErr *out_err)
{
    GPtrArray *list = g_ptr_array_new_with_free_func(
        (GDestroyNotify)rh_dat_info_free);
    if (out_err != NULL)
        *out_err = RH_OK;
    if (store == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return list;
    }

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT id, platform, path, name, version, encoding,"
                        " imported_at, entry_count, skipped, file_sha1"
                        " FROM dats ORDER BY platform, name, path;",
                        &stmt);
    if (err != RH_OK) {
        if (out_err != NULL)
            *out_err = err;
        return list;
    }

    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhDatInfo *info = g_new0(RhDatInfo, 1);
        info->id = sqlite3_column_int64(stmt, 0);
        info->platform = column_str(stmt, 1);
        info->path = column_str(stmt, 2);
        info->name = column_str(stmt, 3);
        info->version = column_str(stmt, 4);
        info->encoding = column_str(stmt, 5);
        info->imported_at = column_str(stmt, 6);
        info->entry_count = sqlite3_column_int64(stmt, 7);
        info->skipped = sqlite3_column_int64(stmt, 8);
        info->file_sha1 = column_str(stmt, 9);
        g_ptr_array_add(list, info);
    }
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE && out_err != NULL)
        *out_err = RH_ERR_DB;
    return list;
}

RhErr store_dat_lookup(RhStore *store, const char *platform, const char *path,
                       gchar **out_file_sha1, gint64 *out_id,
                       gint64 *out_entry_count)
{
    if (out_file_sha1 != NULL)
        *out_file_sha1 = NULL;
    if (out_id != NULL)
        *out_id = 0;
    if (out_entry_count != NULL)
        *out_entry_count = 0;
    if (store == NULL || platform == NULL || path == NULL)
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT file_sha1, id, entry_count FROM dats"
                        " WHERE platform = ? AND path = ?;",
                        &stmt);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, platform);
    bind_text(stmt, 2, path);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        if (out_file_sha1 != NULL)
            *out_file_sha1 = column_str(stmt, 0);
        if (out_id != NULL)
            *out_id = sqlite3_column_int64(stmt, 1);
        if (out_entry_count != NULL)
            *out_entry_count = sqlite3_column_int64(stmt, 2);
    }
    sqlite3_finalize(stmt);
    return RH_OK;
}

static RhDatEntry *read_dat_entry_row(sqlite3_stmt *stmt, int offset)
{
    RhDatEntry *entry = rh_dat_entry_new();
    entry->entry_type = column_str(stmt, offset + 0);
    entry->game_name = column_str(stmt, offset + 1);
    entry->rom_name = column_str(stmt, offset + 2);
    entry->status = column_str(stmt, offset + 3);
    entry->cloneof = column_str(stmt, offset + 4);
    entry->romof = column_str(stmt, offset + 5);
    entry->merge_name = column_str(stmt, offset + 6);
    entry->has_size = sqlite3_column_type(stmt, offset + 7) != SQLITE_NULL;
    entry->size = entry->has_size ? sqlite3_column_int64(stmt, offset + 7) : 0;
    entry->crc32 = column_str(stmt, offset + 8);
    entry->md5 = column_str(stmt, offset + 9);
    entry->sha1 = column_str(stmt, offset + 10);
    return entry;
}

RhErr store_dat_find_by_hash(RhStore *store, const char *algo, const char *hash,
                             gint64 size, const char *platform, GPtrArray **out)
{
    if (out != NULL)
        *out = NULL;
    if (store == NULL || algo == NULL || hash == NULL || out == NULL)
        return RH_ERR_INVALID;

    /* 列名只能来自白名单，绝不把调用方字符串拼进 SQL。 */
    const char *column = NULL;
    if (g_strcmp0(algo, "crc32") == 0)
        column = "e.crc32";
    else if (g_strcmp0(algo, "md5") == 0)
        column = "e.md5";
    else if (g_strcmp0(algo, "sha1") == 0)
        column = "e.sha1";
    if (column == NULL)
        return RH_ERR_INVALID;

    /* WHERE 条件：哈希 + size 可选 + platform 可选。
     * size > 0 时先用 size 缩小碰撞面；size 为 NULL 的条目（<disk>、未给
     * size 的 rom）不参与 size 过滤，否则盘片镜像永远匹配不上。 */
    GString *where = g_string_new(NULL);
    g_string_append_printf(where, "WHERE %s = ?", column);
    if (size > 0)
        g_string_append(where, " AND (e.size IS NULL OR e.size = ?)");
    if (platform != NULL)
        g_string_append(where, " AND d.platform = ?");

    /* SELECT 顺序：dat_id + entry_type + game_name + ... + 4 个 DAT 字段。
     * entry_type 加在 dat_id 之后，read_dat_entry_row 的 offset 从 1 开始。 */
    gchar *sql = g_strdup_printf(
        "SELECT e.dat_id, e.entry_type, e.game_name, e.rom_name, e.status, e.cloneof,"
        " e.romof, e.merge_name, e.size, e.crc32, e.md5, e.sha1,"
        " d.name, d.version, d.path, d.platform"
        " FROM dat_entries e JOIN dats d ON d.id = e.dat_id"
        " %s"
        " ORDER BY e.dat_id, e.game_name, e.rom_name;",
        where->str);
    g_string_free(where, TRUE);

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db, sql, &stmt);
    g_free(sql);
    if (err != RH_OK)
        return err;

    bind_text(stmt, 1, hash);
    int next_param = 2;
    if (size > 0) {
        sqlite3_bind_int64(stmt, next_param++, size);
    }
    if (platform != NULL) {
        bind_text(stmt, next_param++, platform);
    }

    GPtrArray *matches = g_ptr_array_new_with_free_func(rh_dat_match_free_func);
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        RhDatMatch *match = g_new0(RhDatMatch, 1);
        match->dat_id = sqlite3_column_int64(stmt, 0);
        match->entry = read_dat_entry_row(stmt, 1);
        match->dat_name = column_str(stmt, 12);
        match->dat_version = column_str(stmt, 13);
        match->dat_path = column_str(stmt, 14);
        match->platform = column_str(stmt, 15);
        g_ptr_array_add(matches, match);
    }
    if (rc != SQLITE_DONE)
        err = RH_ERR_DB;
    sqlite3_finalize(stmt);

    if (err != RH_OK) {
        g_ptr_array_free(matches, TRUE);
        return err;
    }
    *out = matches;
    return RH_OK;
}

/* 重新判定某平台所有游戏的 DAT 校验结论。
 * 导入 DAT 之后再调用：先前的导入发生在 DAT 之前时，games.rom_status 会一直
 * 停在 'unknown'，主列表「DAT 校验」列与详情页都会显示「未校验」。
 * 判定只做哈希+size 比对（ROM 导入时已算好 crc32/md5/sha1，无需重新读盘）。 */
RhErr store_games_reapply_dat_status(RhStore *store, const char *platform,
                                     guint *out_updated)
{
    if (out_updated != NULL)
        *out_updated = 0;
    if (store == NULL || platform == NULL || platform[0] == '\0')
        return RH_ERR_INVALID;

    sqlite3_stmt *stmt = NULL;
    RhErr err = prepare(store->db,
                        "SELECT COUNT(*) FROM dats WHERE platform = ?1;", &stmt);
    if (err != RH_OK)
        return err;
    sqlite3_bind_text(stmt, 1, platform, -1, SQLITE_TRANSIENT);
    gint64 dat_count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW)
        dat_count = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    if (dat_count == 0)
        return RH_OK;

    /* good / baddump 两条语句只差一个 e.status 条件，共用一个模板。 */
    gchar *sqls[3];
    sqls[0] = g_strdup("UPDATE games SET rom_status = 'unknown' WHERE platform = ?1;");
    const char *const status_conds[2] = {
        "AND (e.status IS NULL OR lower(e.status) <> 'baddump')",
        "AND lower(e.status) = 'baddump'",
    };
    const char *const status_values[2] = { "'good'", "'baddump'" };
    for (int i = 0; i < 2; i++) {
        sqls[i + 1] = g_strdup_printf(
            "UPDATE games SET rom_status = %s WHERE platform = ?1"
            " AND EXISTS (SELECT 1 FROM dat_entries e JOIN dats d ON d.id = e.dat_id"
            "  WHERE d.platform = ?1 %s"
            "   AND EXISTS (SELECT 1 FROM roms r WHERE r.game_id = games.id"
            "     AND (e.size IS NULL OR COALESCE(r.canon_size, r.size) IS NULL"
            "          OR e.size = COALESCE(r.canon_size, r.size))"
            "     AND ((e.crc32 IS NOT NULL"
            "           AND COALESCE(NULLIF(r.canon_crc32,''), r.crc32) IS NOT NULL"
            "           AND lower(e.crc32) = lower(COALESCE(NULLIF(r.canon_crc32,''),"
            "                                                    r.crc32)))"
            "       OR (e.md5 IS NOT NULL AND r.md5 IS NOT NULL"
            "           AND lower(e.md5) = lower(r.md5))"
            "       OR (e.sha1 IS NOT NULL"
            "           AND COALESCE(NULLIF(r.canon_sha1,''), r.sha1) IS NOT NULL"
            "           AND lower(e.sha1) = lower(COALESCE(NULLIF(r.canon_sha1,''),"
            "                                                   r.sha1))))));",
            status_values[i], status_conds[i]);
    }

    guint changed = 0;
    for (int i = 0; i < 3 && err == RH_OK; i++) {
        err = prepare(store->db, sqls[i], &stmt);
        if (err != RH_OK)
            break;
        sqlite3_bind_text(stmt, 1, platform, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE)
            err = RH_ERR_DB;
        sqlite3_finalize(stmt);
        stmt = NULL;
        if (i > 0 && err == RH_OK)
            changed += (guint)sqlite3_changes(store->db);
    }
    for (int i = 0; i < 3; i++)
        g_free(sqls[i]);

    if (err == RH_OK && out_updated != NULL)
        *out_updated = changed;
    return err;
}
