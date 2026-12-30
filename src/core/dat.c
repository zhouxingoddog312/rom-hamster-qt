#include "dat.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <glib/gstdio.h>

#include "rh-hash.h"
#include "rh-path.h"

#define RH_DAT_DEFAULT_CHUNK (64u * 1024u)
#define RH_DAT_DEFAULT_BATCH 2000u
#define RH_DAT_SNIFF_BYTES   (64u * 1024u)

/* ===========================================================================
 * 解码：字节流 → UTF-8（供 GMarkup）
 * ========================================================================= */

typedef enum { DEC_UTF8, DEC_CHARSET } DecMode;

typedef enum {
    DEC_OK = 0,
    DEC_RESTART,   /* UTF-8 严格解码失败，需整份按 GB18030 重来 */
    DEC_ERROR      /* 转换器不可用等硬错误 */
} DecStatus;

typedef struct {
    DecMode      mode;
    gboolean     restartable;  /* 无声明时的 UTF-8：失败可重来 */
    gchar       *charset;
    GIConv       cd;
    gboolean     escaped;
    GByteArray  *carry;        /* 块边界截断的半个字符 */
} Decoder;

static void decoder_reset(Decoder *dec)
{
    if (dec->cd != (GIConv)-1)
        g_iconv_close(dec->cd);
    g_free(dec->charset);
    if (dec->carry != NULL)
        g_byte_array_free(dec->carry, TRUE);
    memset(dec, 0, sizeof *dec);
    dec->cd = (GIConv)-1;
    dec->carry = g_byte_array_new();
}

static void decoder_clear(Decoder *dec)
{
    if (dec->cd != (GIConv)-1)
        g_iconv_close(dec->cd);
    g_free(dec->charset);
    g_byte_array_free(dec->carry, TRUE);
    memset(dec, 0, sizeof *dec);
    dec->cd = (GIConv)-1;
}

static gboolean decoder_use_utf8(Decoder *dec, gboolean restartable)
{
    decoder_reset(dec);
    dec->mode = DEC_UTF8;
    dec->restartable = restartable;
    return TRUE;
}

static gboolean decoder_use_charset(Decoder *dec, const gchar *charset)
{
    decoder_reset(dec);
    dec->mode = DEC_CHARSET;
    dec->charset = g_strdup(charset);
    dec->cd = g_iconv_open("UTF-8", charset);
    return dec->cd != (GIConv)-1;
}

static void append_escaped_byte(GString *out, guchar byte)
{
    g_string_append_printf(out, "%%%02X", byte);
}

/*
 * UTF-8 严格解码。块边界可能截断多字节字符：末尾 <=3 字节先留在 carry，
 * 等下一块拼上再判。restartable 时遇到真正的非法字节返回 DEC_RESTART，
 * 否则逐字节转义（不静默丢弃）。
 */
static DecStatus decode_utf8(Decoder *dec, const gchar *data, gsize len,
                             GString *out, gboolean eof)
{
    GByteArray *buf = g_byte_array_new();
    if (dec->carry->len > 0)
        g_byte_array_append(buf, dec->carry->data, dec->carry->len);
    if (len > 0)
        g_byte_array_append(buf, (const guint8 *)data, len);
    g_byte_array_set_size(dec->carry, 0);

    gsize pos = 0;
    while (pos < buf->len) {
        const gchar *start = (const gchar *)buf->data + pos;
        gsize remaining = buf->len - pos;
        const gchar *bad = NULL;

        if (g_utf8_validate(start, (gssize)remaining, &bad)) {
            g_string_append_len(out, start, (gssize)remaining);
            break;
        }

        gsize valid = (gsize)(bad - start);
        if (valid > 0)
            g_string_append_len(out, start, (gssize)valid);
        pos += valid;

        gsize tail = buf->len - pos;
        if (!eof && tail <= 3) {
            g_byte_array_append(dec->carry, buf->data + pos, tail);
            break;
        }
        if (dec->restartable) {
            g_byte_array_free(buf, TRUE);
            return DEC_RESTART;
        }

        append_escaped_byte(out, buf->data[pos]);
        dec->escaped = TRUE;
        pos++;
    }

    g_byte_array_free(buf, TRUE);
    return DEC_OK;
}

/* 按声明字符集（或 GB18030）转码；非法字节转义后继续。 */
static DecStatus decode_charset(Decoder *dec, const gchar *data, gsize len,
                                GString *out, gboolean eof)
{
    GByteArray *buf = g_byte_array_new();
    if (dec->carry->len > 0)
        g_byte_array_append(buf, dec->carry->data, dec->carry->len);
    if (len > 0)
        g_byte_array_append(buf, (const guint8 *)data, len);
    g_byte_array_set_size(dec->carry, 0);

    gchar *in = (gchar *)buf->data;
    gsize in_left = buf->len;
    gchar outbuf[8192];

    while (in_left > 0) {
        gchar *outp = outbuf;
        gsize out_left = sizeof outbuf - 1;
        gsize rc = g_iconv(dec->cd, &in, &in_left, &outp, &out_left);
        gsize produced = (gsize)(sizeof outbuf - 1) - out_left;
        if (produced > 0)
            g_string_append_len(out, outbuf, (gssize)produced);

        if (rc != (gsize)-1)
            continue;
        if (errno == E2BIG)
            continue;
        if (errno == EINVAL) {
            /* 不完整序列最多 3 字节（GB18030 最长 4 字节）。Windows 的
             * winiconv 对非法字节也报 EINVAL，此时剩余数据远多于 3 字节，
             * 必须按非法字节处理，否则整段剩余 XML 都会被转义打乱。 */
            if (!eof && in_left <= 3) {
                g_byte_array_append(dec->carry, (const guint8 *)in, in_left);
                in_left = 0;
                break;
            }
            append_escaped_byte(out, (guchar)*in);
            dec->escaped = TRUE;
            in++;
            in_left--;
            g_iconv(dec->cd, NULL, NULL, NULL, NULL);
            continue;
        }
        if (errno == EILSEQ) {
            append_escaped_byte(out, (guchar)*in);
            dec->escaped = TRUE;
            in++;
            in_left--;
            /* 清掉可能残留的移位状态，避免一个坏字节污染后续 */
            g_iconv(dec->cd, NULL, NULL, NULL, NULL);
            continue;
        }

        g_byte_array_free(buf, TRUE);
        return DEC_ERROR;
    }

    g_byte_array_free(buf, TRUE);
    return DEC_OK;
}

static DecStatus decoder_feed(Decoder *dec, const gchar *data, gsize len,
                              GString *out, gboolean eof)
{
    if (dec->mode == DEC_UTF8)
        return decode_utf8(dec, data, len, out, eof);
    return decode_charset(dec, data, len, out, eof);
}

/* ===========================================================================
 * 编码嗅探：只看文件开头，不改动解析位置
 * ========================================================================= */

static gchar *sniff_declared_charset(const guchar *buf, gsize len)
{
    gsize head_len = len < 1024 ? len : 1024;
    gchar *head = g_strndup((const gchar *)buf, head_len);
    if (head == NULL)
        return NULL;

    gchar *result = NULL;
    const gchar *p = strstr(head, "<?xml");
    if (p != NULL) {
        const gchar *enc = strstr(p, "encoding");
        if (enc != NULL) {
            const gchar *eq = strchr(enc, '=');
            if (eq != NULL) {
                gchar quote = eq[1];
                if (quote == '"' || quote == '\'') {
                    const gchar *start = eq + 2;
                    const gchar *end = strchr(start, quote);
                    if (end != NULL && end > start)
                        result = g_ascii_strdown(start, (gssize)(end - start));
                }
            }
        }
    }

    g_free(head);
    return result;
}

static gboolean charset_is_utf8(const gchar *charset)
{
    return g_ascii_strcasecmp(charset, "utf-8") == 0 ||
           g_ascii_strcasecmp(charset, "utf8") == 0 ||
           g_ascii_strcasecmp(charset, "us-ascii") == 0 ||
           g_ascii_strcasecmp(charset, "ascii") == 0;
}

/*
 * 读取开头一段判断编码，然后把位置复位。
 * 返回 FALSE 表示文件读失败（位置已尽量复位）。
 */
static gboolean sniff_encoding(FILE *fp, gboolean *out_declared,
                               gchar **out_charset, gboolean *out_guess_gb,
                               RhDatImportStats *stats)
{
    guchar *buf = g_malloc(RH_DAT_SNIFF_BYTES);
    size_t n = fread(buf, 1, RH_DAT_SNIFF_BYTES, fp);
    if (ferror(fp)) {
        g_free(buf);
        return FALSE;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        g_free(buf);
        return FALSE;
    }

    gchar *declared = sniff_declared_charset(buf, (gsize)n);
    *out_declared = declared != NULL;
    *out_guess_gb = FALSE;

    if (declared != NULL) {
        *out_charset = declared; /* 所有权转移 */
        g_strlcpy(stats->encoding, declared, sizeof stats->encoding);
        stats->encoding_declared = TRUE;
        stats->encoding_guessed = FALSE;
        g_free(buf);
        return TRUE;
    }

    /* 无声明：整段样本是合法 UTF-8（末尾半个字符不算）就按 UTF-8，
     * 否则按 GB18030。截断字符最多 3 字节。 */
    const gchar *bad = NULL;
    gboolean utf8 = n == 0 ||
        g_utf8_validate((const gchar *)buf, (gssize)n, &bad);
    if (!utf8 && n - (gsize)(bad - (const gchar *)buf) <= 3)
        utf8 = TRUE;

    if (utf8) {
        *out_charset = NULL;
        g_strlcpy(stats->encoding, "utf-8", sizeof stats->encoding);
    } else {
        *out_charset = g_strdup("GB18030");
        g_strlcpy(stats->encoding, "gb18030", sizeof stats->encoding);
        stats->encoding_guessed = TRUE;
        *out_guess_gb = TRUE;
    }

    g_free(buf);
    return TRUE;
}

/* ===========================================================================
 * Logiqx 解析（GMarkup，流式）
 * ========================================================================= */

typedef enum {
    PARSE_DONE = 0,
    PARSE_RESTART,
    PARSE_CANCEL,
    PARSE_XML_ERROR,
    PARSE_STORE_ERROR,
    PARSE_IO_ERROR
} ParseOutcome;

typedef struct {
    RhStore     *store;
    gint64       dat_id;
    guint        batch_size;
    GPtrArray   *batch;          /* RhDatEntry*，攒批落库 */

    gint64       games;
    gint64       parsed_entries;
    gint64       disk_entries;   /* Clrmamepro disk 元素计数 */
    gint64       skipped;
    gint64       sample_skipped; /* sample 元素跳过计数 */
    gint64       bad_fields;

    GString     *header_name;
    GString     *header_version;
    gboolean     in_header;
    int          text_target;    /* 0 无 / 1 header.name / 2 header.version */

    GChecksum   *file_sha1;      /* 解析过程中顺带算整个文件的 SHA1 */

    gboolean     in_game;
    gboolean     game_malformed;
    gchar       *game_name;
    gchar       *cloneof;
    gchar       *romof;

    RhErr        store_error;
} ParseState;

static RhErr flush_batch(ParseState *state)
{
    if (state->batch->len == 0)
        return RH_OK;

    RhErr err = store_dat_entries_add(state->store, state->dat_id, state->batch);
    g_ptr_array_set_size(state->batch, 0);
    return err;
}

static const gchar *attr_get(const gchar **names, const gchar **values,
                             const gchar *key)
{
    for (int i = 0; names != NULL && names[i] != NULL; i++) {
        if (g_strcmp0(names[i], key) == 0)
            return values[i];
    }
    return NULL;
}

static gchar *trimmed_dup(const gchar *value)
{
    gchar *copy = g_strdup(value != NULL ? value : "");
    g_strstrip(copy);
    return copy;
}

/* 校验并归一化十六进制摘要；长度不符或含非十六进制字符返回 NULL。 */
static gchar *normalize_hash(const gchar *value, gsize expected)
{
    if (value == NULL)
        return NULL;

    gchar *trim = trimmed_dup(value);
    if (trim[0] == '\0') {
        g_free(trim);
        return NULL;
    }
    if (strlen(trim) != expected) {
        g_free(trim);
        return NULL;
    }
    for (const gchar *p = trim; *p != '\0'; p++) {
        if (!g_ascii_isxdigit(*p)) {
            g_free(trim);
            return NULL;
        }
    }
    gchar *lower = g_ascii_strdown(trim, -1);
    g_free(trim);
    return lower;
}

static gboolean parse_size_value(const gchar *value, gint64 *out)
{
    if (value == NULL)
        return FALSE;
    gchar *trim = trimmed_dup(value);
    if (trim[0] == '\0') {
        g_free(trim);
        return FALSE;
    }

    errno = 0;
    gchar *end = NULL;
    gint64 parsed = g_ascii_strtoll(trim, &end, 10);
    gboolean ok = errno == 0 && end != NULL && *end == '\0' && parsed >= 0;
    g_free(trim);
    if (ok)
        *out = parsed;
    return ok;
}

static void reset_game(ParseState *state)
{
    g_free(state->game_name);
    g_free(state->cloneof);
    g_free(state->romof);
    state->game_name = NULL;
    state->cloneof = NULL;
    state->romof = NULL;
    state->in_game = FALSE;
    state->game_malformed = FALSE;
}

static void handle_rom(ParseState *state, const gchar **names,
                       const gchar **values)
{
    if (!state->in_game || state->game_malformed) {
        state->skipped++;
        return;
    }

    const gchar *rom_name = attr_get(names, values, "name");
    if (rom_name == NULL || rom_name[0] == '\0') {
        state->skipped++;
        return;
    }

    RhDatEntry *entry = rh_dat_entry_new();
    entry->entry_type = g_strdup("rom");
    entry->game_name = g_strdup(state->game_name);
    entry->rom_name = trimmed_dup(rom_name);
    entry->status = trimmed_dup(attr_get(names, values, "status"));
    if (entry->status[0] == '\0') {
        g_free(entry->status);
        entry->status = NULL;
    }
    entry->cloneof = g_strdup(state->cloneof);
    entry->romof = g_strdup(state->romof);
    entry->merge_name = trimmed_dup(attr_get(names, values, "merge"));
    if (entry->merge_name[0] == '\0') {
        g_free(entry->merge_name);
        entry->merge_name = NULL;
    }

    const gchar *size = attr_get(names, values, "size");
    if (size != NULL && size[0] != '\0') {
        if (parse_size_value(size, &entry->size))
            entry->has_size = TRUE;
        else
            state->bad_fields++;
    }

    const gchar *crc = attr_get(names, values, "crc");
    const gchar *md5 = attr_get(names, values, "md5");
    const gchar *sha1 = attr_get(names, values, "sha1");

    entry->crc32 = normalize_hash(crc, 8);
    entry->md5 = normalize_hash(md5, 32);
    entry->sha1 = normalize_hash(sha1, 40);
    if (crc != NULL && crc[0] != '\0' && entry->crc32 == NULL)
        state->bad_fields++;
    if (md5 != NULL && md5[0] != '\0' && entry->md5 == NULL)
        state->bad_fields++;
    if (sha1 != NULL && sha1[0] != '\0' && entry->sha1 == NULL)
        state->bad_fields++;

    g_ptr_array_add(state->batch, entry);
    state->parsed_entries++;

    if (state->batch->len >= state->batch_size) {
        RhErr err = flush_batch(state);
        if (err != RH_OK)
            state->store_error = err;
    }
}

/*
 * <disk> 元素：Redump 风格盘片镜像。与 <rom> 的区别——
 *   - 只有 name / sha1 / md5；没有 crc32、size、status、cloneof、merge
 *   - 匹配时不能走 size 优先路径，但 sha1/md5 哈希匹配照常
 */
static void handle_disk(ParseState *state, const gchar **names,
                        const gchar **values)
{
    if (!state->in_game || state->game_malformed) {
        state->skipped++;
        return;
    }

    const gchar *disk_name = attr_get(names, values, "name");
    if (disk_name == NULL || disk_name[0] == '\0') {
        state->skipped++;
        return;
    }

    RhDatEntry *entry = rh_dat_entry_new();
    entry->entry_type = g_strdup("disk");
    entry->game_name = g_strdup(state->game_name);
    entry->rom_name = trimmed_dup(disk_name);
    /* disk 无 status / size / crc32 / merge；保持默认 NULL/0 */
    entry->cloneof = g_strdup(state->cloneof);
    entry->romof = g_strdup(state->romof);

    const gchar *md5 = attr_get(names, values, "md5");
    const gchar *sha1 = attr_get(names, values, "sha1");
    entry->md5 = normalize_hash(md5, 32);
    entry->sha1 = normalize_hash(sha1, 40);
    if (md5 != NULL && md5[0] != '\0' && entry->md5 == NULL)
        state->bad_fields++;
    if (sha1 != NULL && sha1[0] != '\0' && entry->sha1 == NULL)
        state->bad_fields++;

    g_ptr_array_add(state->batch, entry);
    state->parsed_entries++;
    state->disk_entries++;

    if (state->batch->len >= state->batch_size) {
        RhErr err = flush_batch(state);
        if (err != RH_OK)
            state->store_error = err;
    }
}

static void markup_start(GMarkupParseContext *context, const gchar *element,
                         const gchar **names, const gchar **values,
                         gpointer user_data, GError **error)
{
    (void)context;
    (void)error;
    ParseState *state = user_data;

    if (g_strcmp0(element, "header") == 0) {
        state->in_header = TRUE;
        return;
    }
    if (state->in_header) {
        if (g_strcmp0(element, "name") == 0) {
            g_string_truncate(state->header_name, 0);
            state->text_target = 1;
        } else if (g_strcmp0(element, "version") == 0) {
            g_string_truncate(state->header_version, 0);
            state->text_target = 2;
        }
        return;
    }

    if (g_strcmp0(element, "game") == 0 || g_strcmp0(element, "machine") == 0) {
        reset_game(state);
        state->in_game = TRUE;
        const gchar *name = attr_get(names, values, "name");
        state->game_name = trimmed_dup(name);
        if (name == NULL || name[0] == '\0')
            state->game_malformed = TRUE;
        state->cloneof = trimmed_dup(attr_get(names, values, "cloneof"));
        state->romof = trimmed_dup(attr_get(names, values, "romof"));
        if (state->cloneof[0] == '\0') {
            g_free(state->cloneof);
            state->cloneof = NULL;
        }
        if (state->romof[0] == '\0') {
            g_free(state->romof);
            state->romof = NULL;
        }
        return;
    }

    if (g_strcmp0(element, "rom") == 0)
        handle_rom(state, names, values);
    else if (g_strcmp0(element, "disk") == 0)
        handle_disk(state, names, values);
    else if (g_strcmp0(element, "sample") == 0)
        state->sample_skipped++;
}

static void markup_end(GMarkupParseContext *context, const gchar *element,
                       gpointer user_data, GError **error)
{
    (void)context;
    (void)error;
    ParseState *state = user_data;

    if (g_strcmp0(element, "name") == 0 || g_strcmp0(element, "version") == 0)
        state->text_target = 0;
    else if (g_strcmp0(element, "header") == 0)
        state->in_header = FALSE;
    else if (g_strcmp0(element, "game") == 0 ||
             g_strcmp0(element, "machine") == 0) {
        if (state->in_game)
            state->games++;
        reset_game(state);
    }
}

static void markup_text(GMarkupParseContext *context, const gchar *text,
                        gsize len, gpointer user_data, GError **error)
{
    (void)context;
    (void)error;
    ParseState *state = user_data;

    if (state->text_target == 1)
        g_string_append_len(state->header_name, text, (gssize)len);
    else if (state->text_target == 2)
        g_string_append_len(state->header_version, text, (gssize)len);
}

static const GMarkupParser rh_dat_markup_parser = {
    .start_element = markup_start,
    .end_element = markup_end,
    .text = markup_text
};

/* ===========================================================================
 * clrmamepro 文本 DAT（libretro-database 使用的格式）
 *
 * 语法：
 *   clrmamepro ( name "..." version "..." )
 *   game ( name "..." cloneof "..." rom ( name "x" size 1 crc abcd ) )
 * 字符串可带引号，允许 \" 与 \\ 转义；属性顺序不固定。
 * ========================================================================= */

typedef struct {
    const gchar *start;
    const gchar *cur;
    const gchar *end;
} CpReader;

static void cp_skip_ws(CpReader *r)
{
    while (r->cur < r->end && g_ascii_isspace((guchar)*r->cur))
        r->cur++;
}

/* 返回下一个 token；括号作为独立 token 返回。EOF 返回 NULL。 */
static gchar *cp_next(CpReader *r)
{
    cp_skip_ws(r);
    if (r->cur >= r->end)
        return NULL;

    if (*r->cur == '(' || *r->cur == ')') {
        gchar *token = g_strdup(*r->cur == '(' ? "(" : ")");
        r->cur++;
        return token;
    }

    if (*r->cur == '"') {
        r->cur++;
        GString *s = g_string_new(NULL);
        while (r->cur < r->end) {
            gchar c = *r->cur++;
            if (c == '\\' && r->cur < r->end) {
                gchar e = *r->cur++;
                if (e == '"' || e == '\\')
                    g_string_append_c(s, e);
                else {
                    g_string_append_c(s, '\\');
                    g_string_append_c(s, e);
                }
            } else if (c == '"') {
                break;
            } else {
                g_string_append_c(s, c);
            }
        }
        return g_string_free(s, FALSE);
    }

    const gchar *start = r->cur;
    while (r->cur < r->end && !g_ascii_isspace((guchar)*r->cur) &&
           *r->cur != '(' && *r->cur != ')')
        r->cur++;
    return g_strndup(start, (gsize)(r->cur - start));
}

/* 已消费 "("，跳过整个配对的块。 */
static gboolean cp_skip_block(CpReader *r)
{
    gint depth = 1;
    while (depth > 0) {
        gchar *token = cp_next(r);
        if (token == NULL)
            return FALSE;
        if (strcmp(token, "(") == 0)
            depth++;
        else if (strcmp(token, ")") == 0)
            depth--;
        g_free(token);
    }
    return TRUE;
}

/* 读取 "(" ... ")" 内的 key/value 对，供 handle_rom/handle_disk 复用。 */
static gboolean cp_read_attrs(CpReader *r, const gchar **names,
                              const gchar **values, guint *out_count)
{
    cp_skip_ws(r);
    if (r->cur >= r->end || *r->cur != '(')
        return FALSE;
    r->cur++;

    guint count = 0;
    gchar *token = NULL;
    while ((token = cp_next(r)) != NULL) {
        if (strcmp(token, ")") == 0) {
            g_free(token);
            *out_count = count;
            return TRUE;
        }
        gchar *key = g_ascii_strdown(token, -1);
        g_free(token);
        gchar *value = cp_next(r);
        if (value == NULL) {
            g_free(key);
            return FALSE;
        }
        if (strcmp(value, "(") == 0) {
            g_free(value);
            g_free(key);
            if (!cp_skip_block(r))
                return FALSE;
            continue;
        }
        if (count < 15) {
            names[count] = key;
            values[count] = value;
            count++;
        } else {
            g_free(key);
            g_free(value);
        }
    }
    return FALSE;
}

static void cp_free_attrs(const gchar **names, const gchar **values,
                          guint count)
{
    for (guint i = 0; i < count; i++) {
        g_free((gpointer)names[i]);
        g_free((gpointer)values[i]);
    }
}

static ParseOutcome cp_parse_game(CpReader *r, ParseState *state)
{
    cp_skip_ws(r);
    if (r->cur >= r->end || *r->cur != '(')
        return PARSE_DONE;
    r->cur++;

    reset_game(state);
    state->in_game = TRUE;

    gchar *token = NULL;
    while ((token = cp_next(r)) != NULL) {
        if (strcmp(token, ")") == 0) {
            g_free(token);
            state->games++;
            reset_game(state);
            return PARSE_DONE;
        }

        if (strcmp(token, "name") == 0) {
            gchar *value = cp_next(r);
            g_free(state->game_name);
            state->game_name = value != NULL ? value : g_strdup("");
            if (state->game_name[0] == '\0')
                state->game_malformed = TRUE;
        } else if (strcmp(token, "cloneof") == 0 ||
                   strcmp(token, "romof") == 0) {
            gchar *value = cp_next(r);
            gchar **slot = strcmp(token, "cloneof") == 0
                ? &state->cloneof : &state->romof;
            g_free(*slot);
            *slot = value != NULL && value[0] != '\0' ? value : NULL;
            if (*slot == NULL)
                g_free(value);
        } else if (strcmp(token, "rom") == 0 ||
                   strcmp(token, "disk") == 0) {
            const gchar *names[16] = {0};
            const gchar *values[16] = {0};
            guint count = 0;
            if (cp_read_attrs(r, names, values, &count)) {
                if (strcmp(token, "rom") == 0)
                    handle_rom(state, names, values);
                else
                    handle_disk(state, names, values);
                cp_free_attrs(names, values, count);
            }
        } else {
            gchar *value = cp_next(r);
            if (value != NULL && strcmp(value, "(") == 0) {
                if (!cp_skip_block(r)) {
                    g_free(value);
                    g_free(token);
                    return PARSE_DONE;
                }
            }
            g_free(value);
        }
        g_free(token);

        if (state->store_error != RH_OK)
            return PARSE_STORE_ERROR;
    }
    return PARSE_DONE;
}

static ParseOutcome cp_parse(CpReader *r, ParseState *state,
                             const RhDatImportOptions *options,
                             const gchar *path, guint64 total_bytes)
{
    gchar *token = NULL;
    while ((token = cp_next(r)) != NULL) {
        if (strcmp(token, "clrmamepro") == 0) {
            g_free(token);
            cp_skip_ws(r);
            if (r->cur >= r->end || *r->cur != '(')
                continue;
            r->cur++;
            gchar *key = NULL;
            while ((key = cp_next(r)) != NULL) {
                if (strcmp(key, ")") == 0) {
                    g_free(key);
                    break;
                }
                gchar *value = cp_next(r);
                if (value == NULL) {
                    g_free(key);
                    break;
                }
                if (strcmp(value, "(") == 0) {
                    cp_skip_block(r);
                } else if (strcmp(key, "name") == 0) {
                    g_string_truncate(state->header_name, 0);
                    g_string_append(state->header_name, value);
                } else if (strcmp(key, "version") == 0) {
                    g_string_truncate(state->header_version, 0);
                    g_string_append(state->header_version, value);
                }
                g_free(value);
                g_free(key);
            }
            continue;
        }

        if (strcmp(token, "game") == 0) {
            g_free(token);
            ParseOutcome outcome = cp_parse_game(r, state);
            if (outcome != PARSE_DONE)
                return outcome;
            if (options->progress != NULL && state->games % 20 == 0 &&
                !options->progress(path, state->parsed_entries,
                                   (gsize)(r->cur - r->start), total_bytes,
                                   options->user_data))
                return PARSE_CANCEL;
            continue;
        }

        /* 其他顶层块（resource/emulator 等）整体跳过。 */
        gchar *next = cp_next(r);
        if (next != NULL && strcmp(next, "(") == 0)
            cp_skip_block(r);
        g_free(next);
        g_free(token);
    }
    return PARSE_DONE;
}

/* 解码整份文本并交给 clrmamepro 解析器。 */
static ParseOutcome parse_text_document(const gchar *path, Decoder *dec,
                                        ParseState *state,
                                        const RhDatImportOptions *options,
                                        guint64 total_bytes)
{
    gchar *raw = NULL;
    gsize raw_len = 0;
    if (!g_file_get_contents(path, &raw, &raw_len, NULL))
        return PARSE_IO_ERROR;
    if (state->file_sha1 != NULL)
        g_checksum_update(state->file_sha1, (const guchar *)raw,
                          (gssize)raw_len);

    GString *utf8 = g_string_sized_new(raw_len + raw_len / 2 + 16);
    DecStatus ds = decoder_feed(dec, raw, raw_len, utf8, TRUE);
    g_free(raw);

    ParseOutcome outcome;
    if (ds == DEC_RESTART) {
        outcome = PARSE_RESTART;
    } else if (ds == DEC_ERROR) {
        outcome = PARSE_IO_ERROR;
    } else {
        CpReader reader = { .start = utf8->str, .cur = utf8->str,
                            .end = utf8->str + utf8->len };
        outcome = cp_parse(&reader, state, options, path, total_bytes);
    }
    g_string_free(utf8, TRUE);
    return outcome;
}

/* 以首个非空白字符区分 XML 与 clrmamepro 文本；调用后文件位置复位。 */
static gboolean dat_is_text_format(FILE *fp)
{
    guchar buf[4096];
    size_t n = fread(buf, 1, sizeof buf, fp);
    fseek(fp, 0, SEEK_SET);

    size_t i = 0;
    if (n >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF)
        i = 3;
    while (i < n && g_ascii_isspace((gchar)buf[i]))
        i++;
    return i < n && buf[i] != '<';
}

static ParseOutcome parse_document(FILE *fp, Decoder *dec, ParseState *state,
                                   const RhDatImportOptions *options,
                                   const gchar *path, guint64 total_bytes)
{
    GMarkupParseContext *ctx = g_markup_parse_context_new(
        &rh_dat_markup_parser, 0, state, NULL);

    guint chunk_size = options->chunk_size > 0
        ? options->chunk_size : RH_DAT_DEFAULT_CHUNK;
    gchar *buffer = g_malloc(chunk_size);
    ParseOutcome outcome = PARSE_DONE;
    guint64 done = 0;

    while (TRUE) {
        size_t n = fread(buffer, 1, chunk_size, fp);
        if (n == 0)
            break;
        done += n;
        if (state->file_sha1 != NULL)
            g_checksum_update(state->file_sha1, (const guchar *)buffer, (gssize)n);

        GString *utf8 = g_string_sized_new(n + n / 2 + 16);
        DecStatus ds = decoder_feed(dec, buffer, (gsize)n, utf8, FALSE);
        if (ds == DEC_RESTART) {
            g_string_free(utf8, TRUE);
            outcome = PARSE_RESTART;
            goto out;
        }
        if (ds == DEC_ERROR) {
            g_string_free(utf8, TRUE);
            outcome = PARSE_IO_ERROR;
            goto out;
        }

        if (utf8->len > 0) {
            GError *error = NULL;
            gboolean ok = g_markup_parse_context_parse(
                ctx, utf8->str, (gssize)utf8->len, &error);
            g_string_free(utf8, TRUE);
            if (!ok) {
                g_clear_error(&error);
                outcome = PARSE_XML_ERROR;
                goto out;
            }
        } else {
            g_string_free(utf8, TRUE);
        }

        if (state->store_error != RH_OK) {
            outcome = PARSE_STORE_ERROR;
            goto out;
        }

        if (options->progress != NULL &&
            !options->progress(path, state->parsed_entries, done, total_bytes,
                               options->user_data)) {
            outcome = PARSE_CANCEL;
            goto out;
        }
    }

    if (ferror(fp)) {
        outcome = PARSE_IO_ERROR;
        goto out;
    }

    /* 收尾：处理 carry 里残留的半个字符 */
    {
        GString *tail = g_string_new(NULL);
        DecStatus ds = decoder_feed(dec, "", 0, tail, TRUE);
        if (ds == DEC_RESTART) {
            g_string_free(tail, TRUE);
            outcome = PARSE_RESTART;
            goto out;
        }
        if (ds == DEC_ERROR) {
            g_string_free(tail, TRUE);
            outcome = PARSE_IO_ERROR;
            goto out;
        }
        if (tail->len > 0) {
            GError *error = NULL;
            if (!g_markup_parse_context_parse(ctx, tail->str, (gssize)tail->len,
                                              &error)) {
                g_clear_error(&error);
                g_string_free(tail, TRUE);
                outcome = PARSE_XML_ERROR;
                goto out;
            }
        }
        g_string_free(tail, TRUE);
    }

    {
        GError *error = NULL;
        if (!g_markup_parse_context_end_parse(ctx, &error)) {
            g_clear_error(&error);
            outcome = PARSE_XML_ERROR;
        }
    }

out:
    g_markup_parse_context_free(ctx);
    g_free(buffer);
    return outcome;
}

/* ===========================================================================
 * 导入入口
 * ========================================================================= */

void rh_dat_import_stats_clear(RhDatImportStats *stats)
{
    if (stats != NULL)
        memset(stats, 0, sizeof *stats);
}

static void parse_state_init(ParseState *state, RhStore *store,
                             const RhDatImportOptions *options)
{
    memset(state, 0, sizeof *state);
    state->store = store;
    state->batch_size = options->batch_size > 0
        ? options->batch_size : RH_DAT_DEFAULT_BATCH;
    state->batch = g_ptr_array_new_with_free_func(rh_dat_entry_free_func);
    state->header_name = g_string_new(NULL);
    state->header_version = g_string_new(NULL);
    state->file_sha1 = g_checksum_new(G_CHECKSUM_SHA1);
    state->store_error = RH_OK;
}

static void parse_state_clear(ParseState *state)
{
    if (state->batch != NULL)
        g_ptr_array_free(state->batch, TRUE);
    if (state->header_name != NULL)
        g_string_free(state->header_name, TRUE);
    if (state->header_version != NULL)
        g_string_free(state->header_version, TRUE);
    if (state->file_sha1 != NULL)
        g_checksum_free(state->file_sha1);
    reset_game(state);
}

/* ===========================================================================
 * 本地 DAT 归档：导入前统一放进缓存目录
 * ========================================================================= */

/* 两份文件内容是否相同：只比 SHA1，够用且不读第二遍到内存。 */
static gboolean same_file_content(const char *a, const char *b)
{
    RhHashResult ha;
    RhHashResult hb;
    RhHashOptions opts = { .flags = RH_HASH_SHA1 };
    if (rh_hash_file(a, &opts, &ha) != RH_OK)
        return FALSE;
    if (rh_hash_file(b, &opts, &hb) != RH_OK)
        return FALSE;
    return ha.has_sha1 && hb.has_sha1 && g_strcmp0(ha.sha1, hb.sha1) == 0;
}

/* 流式复制，先写 .part 再改名：中途失败不会留下半份 DAT。 */
static RhErr copy_stream(const char *src, const char *dst)
{
    FILE *in = g_fopen(src, "rb");
    if (in == NULL)
        return RH_ERR_IO;
    gchar *tmp = g_strconcat(dst, ".part", NULL);
    FILE *out = g_fopen(tmp, "wb");
    if (out == NULL) {
        fclose(in);
        g_free(tmp);
        return RH_ERR_IO;
    }

    RhErr err = RH_OK;
    gchar buf[64 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            err = RH_ERR_IO;
            break;
        }
    }
    if (ferror(in))
        err = RH_ERR_IO;
    fclose(in);
    if (fclose(out) != 0 && err == RH_OK)
        err = RH_ERR_IO;
    if (err == RH_OK && g_rename(tmp, dst) != 0)
        err = RH_ERR_IO;
    if (err != RH_OK)
        g_remove(tmp);
    g_free(tmp);
    return err;
}

/*
 * 本地 DAT 一律先复制进缓存目录再建索引：
 *   - GUI 用户习惯把 .dat 直接丢进 dats 目录；
 *   - CLI dat import 指向任意位置。
 * 两种入口因此落在同一处，库不再依赖外部文件（移动/清理仓库不会丢索引来源）。
 * 同名文件已存在时：内容相同直接复用，不同则加 (2)(3) 序号，不覆盖用户文件。
 * 返回要索引的路径（新分配，调用方 g_free）；失败返回 NULL 并写 out_err。
 */
static gchar *cache_local_dat(const char *path, RhErr *out_err)
{
    *out_err = RH_OK;
    gchar *dir = rh_path_dat_cache_dir();
    gchar *abs = g_canonicalize_filename(path, NULL);
    gchar *cache_abs = g_canonicalize_filename(dir, NULL);
    gchar *prefix = g_strconcat(cache_abs, G_DIR_SEPARATOR_S, NULL);
    const gboolean in_cache = g_str_has_prefix(abs, prefix);
    g_free(prefix);
    g_free(cache_abs);

    if (in_cache) {
        g_free(dir);
        return abs;
    }

    if (g_mkdir_with_parents(dir, 0755) != 0) {
        g_free(abs);
        g_free(dir);
        *out_err = RH_ERR_IO;
        return NULL;
    }

    gchar *base = g_path_get_basename(abs);
    gchar *target = g_build_filename(dir, base, NULL);
    if (g_file_test(target, G_FILE_TEST_EXISTS) &&
        same_file_content(abs, target)) {
        /* 同一份内容已经归档：复用现有文件，不重复复制也不产生副本。 */
        g_free(base);
        g_free(abs);
        g_free(dir);
        return target;
    }
    /* 同名不同内容 = 用户重导了一份更新的 DAT：覆盖归档，保持「重导即替换」
     * 的语义（与 dat update 一致），避免 dats 目录里堆积 (2)(3) 副本。 */

    RhErr err = copy_stream(abs, target);
    g_free(base);
    g_free(abs);
    g_free(dir);
    if (err != RH_OK) {
        g_free(target);
        *out_err = err;
        return NULL;
    }
    return target;
}

/*
 * 同一个 DAT 内容只保留一条索引：旧版本把本地 DAT 索引在外部路径（如源码树
 * fixtures 下），重新导入会把文件归档进 dats，于是同一内容出现两条记录。
 * 成功导入后按 SHA1 清掉指向其他路径的同内容记录，让库收敛到缓存文件。
 */
static void drop_stale_dat_rows(RhStore *store, const char *platform,
                                const char *keep_path)
{
    RhHashResult hash;
    RhHashOptions opts = { .flags = RH_HASH_SHA1 };
    if (rh_hash_file(keep_path, &opts, &hash) != RH_OK || !hash.has_sha1)
        return;

    RhErr err = RH_OK;
    GPtrArray *rows = store_dat_list(store, &err);
    if (err != RH_OK) {
        g_ptr_array_unref(rows);
        return;
    }
    for (guint i = 0; i < rows->len; i++) {
        const RhDatInfo *info = g_ptr_array_index(rows, i);
        if (g_strcmp0(info->platform, platform) != 0)
            continue;
        if (g_strcmp0(info->path, keep_path) == 0)
            continue;
        if (g_strcmp0(info->file_sha1, hash.sha1) != 0)
            continue;
        (void)store_dat_abort(store, info->id);
    }
    g_ptr_array_unref(rows);
}

static RhErr dat_import_file(RhStore *store, const char *path,
                             const RhDatImportOptions *options,
                             RhDatImportStats *out_stats)
{
    RhDatImportStats stats;
    rh_dat_import_stats_clear(&stats);
    if (out_stats != NULL)
        *out_stats = stats;

    if (store == NULL || path == NULL || options == NULL ||
        options->platform == NULL || options->platform[0] == '\0')
        return RH_ERR_INVALID;
    if (!g_utf8_validate(path, -1, NULL))
        return RH_ERR_INVALID;
    /* DAT 导入是独立事务：调用方已开事务时语义不清，直接拒绝。 */
    if (store_in_transaction(store))
        return RH_ERR_INVALID;

    GStatBuf st;
    if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return RH_ERR_IO;
    guint64 total_bytes = (guint64)st.st_size;

    /*
     * 内容未变则跳过重建：已导入过同一 (platform, path) 时，先比对文件
     * SHA1。相同直接返回，省掉整次解析与索引重建；不同则照常重建。
     * 这是唯一一处"为了比较而多读一遍"的场景，只在重导时发生。
     */
    if (!options->force) {
        gchar *stored_sha1 = NULL;
        gint64 stored_id = 0;
        gint64 stored_entries = 0;
        RhErr lookup = store_dat_lookup(store, options->platform, path,
                                        &stored_sha1, &stored_id,
                                        &stored_entries);
        if (lookup != RH_OK) {
            g_free(stored_sha1);
            return lookup;
        }
        if (stored_sha1 != NULL) {
            RhHashResult file_hash;
            RhHashOptions hash_options = { .flags = RH_HASH_SHA1 };
            RhErr hash_err = rh_hash_file(path, &hash_options, &file_hash);
            if (hash_err == RH_OK && file_hash.has_sha1 &&
                g_strcmp0(file_hash.sha1, stored_sha1) == 0) {
                stats.unchanged = TRUE;
                stats.entry_count = stored_entries;
                g_free(stored_sha1);
                /* 内容没变也要重算校验结论：库里的记录可能是上次校验之后
                 * 才导入的，这里是最省事的一次「补校验」机会。 */
                (void)store_games_reapply_dat_status(store, options->platform,
                                                     NULL);
                if (out_stats != NULL)
                    *out_stats = stats;
                return RH_OK;
            }
        }
        g_free(stored_sha1);
    }

    FILE *fp = g_fopen(path, "rb");
    if (fp == NULL)
        return RH_ERR_IO;

    gboolean text_format = dat_is_text_format(fp);

    gboolean declared = FALSE;
    gchar *charset = NULL;
    gboolean guess_gb = FALSE;
    if (!sniff_encoding(fp, &declared, &charset, &guess_gb, &stats)) {
        fclose(fp);
        return RH_ERR_IO;
    }

    Decoder dec;
    memset(&dec, 0, sizeof dec);
    dec.cd = (GIConv)-1;
    dec.carry = g_byte_array_new();

    gboolean decoder_ok;
    if (declared && charset_is_utf8(charset))
        decoder_ok = decoder_use_utf8(&dec, FALSE);
    else if (declared)
        decoder_ok = decoder_use_charset(&dec, charset);
    else if (charset != NULL) /* 嗅探为 GB18030 */
        decoder_ok = decoder_use_charset(&dec, charset);
    else
        decoder_ok = decoder_use_utf8(&dec, TRUE);

    g_free(charset);
    if (!decoder_ok) {
        decoder_clear(&dec);
        fclose(fp);
        return RH_ERR_UNSUPPORTED;
    }

    RhErr err = store_begin(store);
    if (err != RH_OK) {
        decoder_clear(&dec);
        fclose(fp);
        return err;
    }

    gint64 dat_id = 0;
    err = store_dat_begin(store, options->platform, path,
                          options->dat_name, options->dat_version,
                          stats.encoding, &dat_id);
    if (err != RH_OK) {
        store_rollback(store);
        decoder_clear(&dec);
        fclose(fp);
        return err;
    }

    ParseState state;
    parse_state_init(&state, store, options);
    state.dat_id = dat_id;

    ParseOutcome outcome = text_format
        ? parse_text_document(path, &dec, &state, options, total_bytes)
        : parse_document(fp, &dec, &state, options, path, total_bytes);

    /* 无声明且 UTF-8 解码失败：回滚后按 GB18030 重来一次。 */
    if (outcome == PARSE_RESTART) {
        parse_state_clear(&state);
        store_rollback(store);

        stats.encoding_guessed = TRUE;
        stats.encoding_declared = FALSE;
        g_strlcpy(stats.encoding, "gb18030", sizeof stats.encoding);
        if (!decoder_use_charset(&dec, "GB18030")) {
            decoder_clear(&dec);
            fclose(fp);
            return RH_ERR_UNSUPPORTED;
        }

        if (fseek(fp, 0, SEEK_SET) != 0) {
            decoder_clear(&dec);
            fclose(fp);
            return RH_ERR_IO;
        }

        err = store_begin(store);
        if (err != RH_OK) {
            decoder_clear(&dec);
            fclose(fp);
            return err;
        }
        err = store_dat_begin(store, options->platform, path,
                              options->dat_name, options->dat_version,
                              stats.encoding, &dat_id);
        if (err != RH_OK) {
            store_rollback(store);
            decoder_clear(&dec);
            fclose(fp);
            return err;
        }

        parse_state_init(&state, store, options);
        state.dat_id = dat_id;
        outcome = text_format
            ? parse_text_document(path, &dec, &state, options, total_bytes)
            : parse_document(fp, &dec, &state, options, path, total_bytes);
    }

    stats.encoding_guessed = stats.encoding_guessed || guess_gb;
    stats.escaped = dec.escaped != 0;
    stats.games = state.games;
    stats.skipped = state.skipped;
    stats.bad_fields = state.bad_fields;
    stats.disk_entries = state.disk_entries;
    stats.sample_skipped = state.sample_skipped;
    stats.cancelled = outcome == PARSE_CANCEL;
    stats.xml_error = outcome == PARSE_XML_ERROR;

    {
        const gchar *label = dec.mode == DEC_UTF8 ? "utf-8" : dec.charset;
        gchar *lower = g_ascii_strdown(label != NULL ? label : "utf-8", -1);
        g_strlcpy(stats.encoding, lower, sizeof stats.encoding);
        g_free(lower);
    }

    if (outcome == PARSE_CANCEL) {
        parse_state_clear(&state);
        store_rollback(store);
        decoder_clear(&dec);
        fclose(fp);
        if (out_stats != NULL)
            *out_stats = stats;
        return RH_ERR_CANCELLED;
    }

    if (outcome == PARSE_STORE_ERROR || outcome == PARSE_IO_ERROR) {
        RhErr failure = state.store_error != RH_OK ? state.store_error : RH_ERR_IO;
        parse_state_clear(&state);
        store_rollback(store);
        decoder_clear(&dec);
        fclose(fp);
        return failure;
    }

    /* XML 结构错误不整体失败：把出错前攒下的条目落库，报告 xml_error。 */
    err = flush_batch(&state);
    if (err == RH_OK) {
        gchar *header_name = g_strstrip(g_strdup(state.header_name->str));
        gchar *header_version = g_strstrip(g_strdup(state.header_version->str));

        gchar *basename = g_path_get_basename(path);
        const gchar *final_name = options->dat_name;
        if (final_name == NULL || final_name[0] == '\0')
            final_name = header_name[0] != '\0' ? header_name : basename;
        const gchar *final_version = options->dat_version;
        if (final_version == NULL || final_version[0] == '\0')
            final_version = header_version[0] != '\0' ? header_version : NULL;

        gchar *file_sha1 = state.file_sha1 != NULL
            ? g_strdup(g_checksum_get_string(state.file_sha1)) : NULL;
        err = store_dat_finish(store, dat_id, final_name, final_version,
                               file_sha1, stats.skipped, &stats.entry_count);
        g_free(file_sha1);
        g_free(header_name);
        g_free(header_version);
        g_free(basename);
    }

    gint64 entry_count = stats.entry_count;
    parse_state_clear(&state);

    if (err == RH_OK && entry_count == 0) {
        /* 一条都没解析出来：不是可用的 DAT，回滚不留空壳。 */
        store_rollback(store);
        decoder_clear(&dec);
        fclose(fp);
        return RH_ERR_INVALID;
    }

    /* 索引重建后重算该平台的校验结论：ROM 若在 DAT 之前导入，rom_status
     * 会一直停在 unknown（主列表「DAT 校验」列与详情页都显示未校验）。 */
    if (err == RH_OK)
        (void)store_games_reapply_dat_status(store, options->platform, NULL);

    if (err == RH_OK)
        err = store_commit(store);
    else
        store_rollback(store);

    decoder_clear(&dec);
    fclose(fp);

    if (err == RH_OK) {
        /* 同一份 DAT 内容只留一条索引：清掉旧版本索在外部路径的记录，
         * 让库收敛到缓存目录中的这一份。 */
        drop_stale_dat_rows(store, options->platform, path);
        (void)store_games_reapply_dat_status(store, options->platform, NULL);
    }

    if (out_stats != NULL)
        *out_stats = stats;
    return err;
}

RhErr rh_dat_import(RhStore *store, const char *path,
                    const RhDatImportOptions *options,
                    RhDatImportStats *out_stats)
{
    /* 参数校验在实现里重复一次也没关系：非法参数时不该去复制文件。 */
    if (store == NULL || path == NULL || options == NULL ||
        options->platform == NULL || options->platform[0] == '\0')
        return RH_ERR_INVALID;
    if (!g_utf8_validate(path, -1, NULL))
        return RH_ERR_INVALID;

    RhErr copy_err = RH_OK;
    gchar *index_path = cache_local_dat(path, &copy_err);
    if (index_path == NULL)
        return copy_err != RH_OK ? copy_err : RH_ERR_IO;

    RhErr err = dat_import_file(store, index_path, options, out_stats);
    g_free(index_path);
    return err;
}

/* ===========================================================================
 * 匹配
 * ========================================================================= */

RhDatMatchKind rh_dat_match(RhStore *store, const RhHashResult *hash,
                            const char *platform, GPtrArray **out_matches,
                            RhErr *out_err)
{
    if (out_err != NULL)
        *out_err = RH_OK;
    if (out_matches != NULL)
        *out_matches = NULL;
    if (store == NULL || hash == NULL || out_matches == NULL) {
        if (out_err != NULL)
            *out_err = RH_ERR_INVALID;
        return RH_DAT_MATCH_NONE;
    }

    /* 抗碰撞优先：sha1 → md5 → crc32，前一种有命中就停。
     * sha1 是 DAT 生态的事实标准（No-Intro / Redump 都要求），碰撞概率最低；
     * crc32 无密码学安全性，仅作为最后兜底（部分旧 DAT 只有 crc）。
     * 每次查询都先按 size 缩小范围（store_dat_find_by_hash 的 size 参数）。 */
    typedef struct {
        const char *algo;
        gboolean    available;
        gchar      *value;
    } Probe;

    gchar crc_text[9] = {0};
    gchar *crc = NULL;
    if (hash->has_crc32) {
        g_snprintf(crc_text, sizeof crc_text, "%08x", hash->crc32);
        crc = crc_text;
    }

    Probe probes[3] = {
        { "sha1", hash->has_sha1 && hash->sha1[0] != '\0', (gchar *)hash->sha1 },
        { "md5",  hash->has_md5 && hash->md5[0] != '\0',   (gchar *)hash->md5 },
        { "crc32", crc != NULL, crc }
    };

    for (int i = 0; i < 3; i++) {
        if (!probes[i].available)
            continue;

        GPtrArray *matches = NULL;
        RhErr err = store_dat_find_by_hash(store, probes[i].algo, probes[i].value,
                                           (gint64)hash->size, platform, &matches);
        if (err != RH_OK) {
            if (out_err != NULL)
                *out_err = err;
            return RH_DAT_MATCH_NONE;
        }
        if (matches->len == 0) {
            g_ptr_array_unref(matches);
            continue;
        }

        *out_matches = matches;
        return matches->len == 1 ? RH_DAT_MATCH_UNIQUE : RH_DAT_MATCH_AMBIGUOUS;
    }

    GPtrArray *empty = g_ptr_array_new_with_free_func(rh_dat_match_free_func);
    *out_matches = empty;
    return RH_DAT_MATCH_NONE;
}
