/* logwire.c - log records between cncd and the controller */
#include "logwire.h"
#include "gz.h"

#include <stdlib.h>
#include <string.h>

static void put_varint(sb_t *b, uint64_t v)
{
    while (v >= 0x80) {
        sb_addc(b, (char)(v | 0x80));
        v >>= 7;
    }
    sb_addc(b, (char)v);
}

static int get_varint(const uint8_t **p, const uint8_t *end, uint64_t *v)
{
    uint64_t r = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (*p >= end)
            return -1;
        uint8_t c = *(*p)++;
        r |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) {
            *v = r;
            return 0;
        }
    }
    return -1;
}

void logblock_add(logblock_t *b, const logrec_t *r)
{
    int64_t d = r->ms - b->prev_ms;
    put_varint(&b->raw, ((uint64_t)d << 1) ^ (uint64_t)(d >> 63));
    sb_addc(&b->raw, (char)r->level);
    put_varint(&b->raw, r->seq - b->prev_seq);
    put_varint(&b->raw, (uint64_t)(r->file + 1));
    put_varint(&b->raw, r->offset);
    put_varint(&b->raw, r->len);
    sb_addn(&b->raw, r->text, r->len);
    b->prev_ms = r->ms;
    b->prev_seq = r->seq;
    b->n++;
}

void logblock_take(logblock_t *b, tlv_t *body)
{
    char *z;
    size_t zl;
    deflate_raw(b->raw.s, b->raw.len, &z, &zl);
    tlv_add(body, 1, (const uint8_t *)z, zl);
    tlv_add_u32(body, 2, (uint32_t)b->raw.len);
    tlv_add_u32(body, 3, b->n);
    free(z);
    b->raw.len = 0;
    b->n = 0;
    b->prev_ms = 0;
    b->prev_seq = 0;
}

void logblock_free(logblock_t *b)
{
    sb_free(&b->raw);
    memset(b, 0, sizeof *b);
}

int logblock_read(const uint8_t *body, size_t len, logrec_fn fn, void *ctx, char **err)
{
    const uint8_t *z, *p, *end;
    size_t zl, rl;
    char *raw;
    uint32_t want = tlv_get_u32(body, len, 2, 0), n = tlv_get_u32(body, len, 3, 0), got = 0;
    int64_t ms = 0;
    uint64_t seq = 0;
    int rc = 0;

    if (tlv_get(body, len, 1, 0, &z, &zl) < 0) {
        *err = xstrdup("a log block without records");
        return -1;
    }
    if (inflate_raw(z, zl, LOGBLOCK_MAX, &raw, &rl, err) < 0)
        return -1;
    if (rl != want) {
        free(raw);
        *err = xasprintf("a log block of %zu bytes says it has %u", rl, want);
        return -1;
    }
    p = (const uint8_t *)raw;
    end = p + rl;
    while (p < end) {
        uint64_t zz, dseq, file, off, tl;
        logrec_t r = {0};
        if (get_varint(&p, end, &zz) < 0 || p >= end)
            goto bad;
        r.level = *p++;
        if (get_varint(&p, end, &dseq) < 0 || get_varint(&p, end, &file) < 0 || get_varint(&p, end, &off) < 0 ||
            get_varint(&p, end, &tl) < 0 || tl > (uint64_t)(end - p))
            goto bad;
        ms += (int64_t)((zz >> 1) ^ (~(zz & 1) + 1));
        seq += dseq;
        r.ms = ms;
        r.seq = seq;
        r.file = (int)file - 1;
        r.offset = off;
        r.text = (const char *)p;
        r.len = (size_t)tl;
        p += tl;
        got++;
        if ((rc = fn(ctx, &r)) != 0)
            break;
    }
    if (!rc && got != n) {
        free(raw);
        *err = xasprintf("a log block with %u records says it has %u", got, n);
        return -1;
    }
    free(raw);
    return rc;
bad:
    free(raw);
    *err = xstrdup("a damaged log block");
    return -1;
}

/* ---- the request ---- */

void logq_encode(const logq_t *q, tlv_t *t)
{
    char num[32];
    tlv_add_u32(t, 1, q->port);
    tlv_add(t, 2, q->token, LOG_TOKEN);
    for (int i = 0; i < q->nsrc; i++) {
        const logsrc_t *s = &q->src[i];
        tlv_t n = {0};
        tlv_add_str(&n, 1, s->name);
        if (s->path)
            tlv_add_str(&n, 2, s->path);
        if (s->journal)
            tlv_add_str(&n, 3, s->journal);
        if (s->format)
            tlv_add_str(&n, 4, s->format);
        if (s->tz)
            tlv_add_str(&n, 5, s->tz);
        if (s->redact)
            tlv_add_str(&n, 6, s->redact);
        if (s->service)
            tlv_add_str(&n, 7, s->service);
        tlv_add(t, 3, n.buf, n.len);
        tlv_free(&n);
    }
    snprintf(num, sizeof num, "%lld", (long long)q->since);
    tlv_add_str(t, 4, num);
    snprintf(num, sizeof num, "%lld", (long long)q->until);
    tlv_add_str(t, 5, num);
    tlv_add_u32(t, 6, (uint32_t)q->min_level);
    if (q->grep)
        tlv_add_str(t, 7, q->grep);
    if (q->follow)
        tlv_add_u32(t, 8, 1);
}

static int64_t get_ms(const uint8_t *b, size_t l, uint8_t tag)
{
    char *s = tlv_get_str(b, l, tag, 0);
    int64_t v = s ? strtoll(s, NULL, 10) : 0;
    free(s);
    return v;
}

int logq_decode(const uint8_t *body, size_t len, logq_t *q, char **err)
{
    const uint8_t *v;
    size_t vl;
    memset(q, 0, sizeof *q);
    q->port = tlv_get_u32(body, len, 1, 0);
    if (!q->port || q->port > 65535 || tlv_get(body, len, 2, 0, &v, &vl) < 0 || vl != LOG_TOKEN) {
        *err = xstrdup("a log request needs a port and a token");
        return -1;
    }
    memcpy(q->token, v, LOG_TOKEN);
    for (int i = 0; tlv_get(body, len, 3, i, &v, &vl) == 0; i++) {
        logsrc_t *s;
        q->src = xrealloc(q->src, sizeof(logsrc_t) * (size_t)(q->nsrc + 1));
        s = &q->src[q->nsrc++];
        memset(s, 0, sizeof *s);
        s->name = tlv_get_str(v, vl, 1, 0);
        s->path = tlv_get_str(v, vl, 2, 0);
        s->journal = tlv_get_str(v, vl, 3, 0);
        s->format = tlv_get_str(v, vl, 4, 0);
        s->tz = tlv_get_str(v, vl, 5, 0);
        s->redact = tlv_get_str(v, vl, 6, 0);
        s->service = tlv_get_str(v, vl, 7, 0);
        if (!s->name || (!s->path == !s->journal)) {
            *err = xasprintf("log source %d needs a name and either a path or a journal unit", i + 1);
            logq_free(q);
            return -1;
        }
    }
    q->since = get_ms(body, len, 4);
    q->until = get_ms(body, len, 5);
    q->min_level = (int)tlv_get_u32(body, len, 6, 0);
    q->grep = tlv_get_str(body, len, 7, 0);
    q->follow = tlv_get_u32(body, len, 8, 0) == 1;
    return 0;
}

void logq_free(logq_t *q)
{
    logsrc_free(q->src, q->nsrc);
    free(q->grep);
    memset(q, 0, sizeof *q);
}
