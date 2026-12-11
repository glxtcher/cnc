/* gz.c - reading gzip files as a stream (RFC 1951 inflate, RFC 1952 members)
 *
 * Huffman codes are decoded canonically, one bit at a time against the count
 * of codes per length: small, and fast enough for log files. Output goes into
 * a 64 KiB ring that holds the 32 KiB a back reference may reach plus up to
 * 32 KiB not yet handed to the callback.
 */
#define _GNU_SOURCE
#include "gz.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

#define WSIZE 65536u
#define WMASK (WSIZE - 1)
#define MAXBITS 15

typedef struct {
    short count[MAXBITS + 1];
    short symbol[288];
} huff_t;

typedef struct {
    FILE *f;
    uint32_t bitbuf;
    int bitcnt;
    int eof;          /* input ran out */
    const char *bad;  /* why the data is not valid deflate */
    unsigned char win[WSIZE];
    uint64_t pos, flushed;
    uint32_t crc;
    gz_out_fn out;
    void *ctx;
    int stopped;
} inf_t;

static uint32_t crc_table[256];

uint32_t crc32_update(uint32_t crc, const void *p, size_t n)
{
    const unsigned char *b = p;
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *b++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

static int byte_in(inf_t *s)
{
    int c = getc(s->f);
    if (c == EOF) {
        s->eof = 1;
        return 0;
    }
    return c;
}

/* n bits, least significant first */
static uint32_t bits(inf_t *s, int n)
{
    uint32_t v;
    while (s->bitcnt < n) {
        s->bitbuf |= (uint32_t)byte_in(s) << s->bitcnt;
        s->bitcnt += 8;
    }
    v = s->bitbuf & ((1u << n) - 1);
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

/* hands what is not yet out to the callback, in at most two pieces of the ring */
static void flush(inf_t *s)
{
    while (s->flushed < s->pos && !s->stopped) {
        size_t at = (size_t)(s->flushed & WMASK), n = (size_t)(s->pos - s->flushed);
        if (at + n > WSIZE)
            n = WSIZE - at;
        s->crc = crc32_update(s->crc, s->win + at, n);
        if (s->out(s->ctx, (const char *)s->win + at, n))
            s->stopped = 1;
        s->flushed += n;
    }
}

static void put(inf_t *s, unsigned char c)
{
    s->win[s->pos++ & WMASK] = c;
    if (s->pos - s->flushed >= WSIZE / 2)
        flush(s);
}

/* canonical code from lengths; 0 complete, > 0 incomplete, < 0 over-subscribed */
static int build(huff_t *h, const short *length, int n)
{
    short offs[MAXBITS + 1];
    int left = 1;
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++)
        h->count[length[i]]++;
    if (h->count[0] == n)
        return 0;
    for (int len = 1; len <= MAXBITS; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }
    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++)
        offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++)
        if (length[i])
            h->symbol[offs[length[i]]++] = (short)i;
    return left;
}

static int decode(inf_t *s, const huff_t *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= MAXBITS; len++) {
        int count = h->count[len];
        code |= (int)bits(s, 1);
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
        if (s->eof)
            break;
    }
    s->bad = s->eof ? "cut short" : "invalid Huffman code";
    return -1;
}

static const short LBASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const short LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const short DBASE[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,  25,   33,   49,   65,   97,   129,
                                193,  257,  385,  513,  769,  1025,  1537,  2049,  3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const short DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(inf_t *s, const huff_t *lencode, const huff_t *distcode)
{
    for (;;) {
        int sym = decode(s, lencode);
        if (sym < 0 || s->eof)
            return -1;
        if (sym < 256) {
            put(s, (unsigned char)sym);
        } else if (sym == 256) {
            return 0;
        } else {
            int len, dist;
            sym -= 257;
            if (sym >= 29) {
                s->bad = "invalid length code";
                return -1;
            }
            len = LBASE[sym] + (int)bits(s, LEXT[sym]);
            sym = decode(s, distcode);
            if (sym < 0 || sym >= 30) {
                s->bad = "invalid distance code";
                return -1;
            }
            dist = DBASE[sym] + (int)bits(s, DEXT[sym]);
            if ((uint64_t)dist > s->pos || dist > 32768) {
                s->bad = "distance before the start";
                return -1;
            }
            while (len--)
                put(s, s->win[(s->pos - (uint64_t)dist) & WMASK]);
        }
        if (s->stopped)
            return 0;
    }
}

static int stored(inf_t *s)
{
    unsigned len, nlen;
    s->bitbuf = 0;
    s->bitcnt = 0; /* to a byte boundary */
    len = (unsigned)byte_in(s);
    len |= (unsigned)byte_in(s) << 8;
    nlen = (unsigned)byte_in(s);
    nlen |= (unsigned)byte_in(s) << 8;
    if (s->eof || len != (~nlen & 0xffff)) {
        s->bad = "stored block length does not match";
        return -1;
    }
    while (len-- && !s->stopped) {
        int c = byte_in(s);
        if (s->eof)
            return -1;
        put(s, (unsigned char)c);
    }
    return 0;
}

static int fixed(inf_t *s)
{
    static huff_t lencode, distcode;
    static int built;
    if (!built) {
        short lengths[288];
        int i = 0;
        for (; i < 144; i++)
            lengths[i] = 8;
        for (; i < 256; i++)
            lengths[i] = 9;
        for (; i < 280; i++)
            lengths[i] = 7;
        for (; i < 288; i++)
            lengths[i] = 8;
        build(&lencode, lengths, 288);
        for (i = 0; i < 30; i++)
            lengths[i] = 5;
        build(&distcode, lengths, 30);
        built = 1;
    }
    return codes(s, &lencode, &distcode);
}

static int dynamic(inf_t *s)
{
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[320];
    huff_t lencode, distcode;
    int nlen = (int)bits(s, 5) + 257, ndist = (int)bits(s, 5) + 1, ncode = (int)bits(s, 4) + 4, index, err;

    if (nlen > 286 || ndist > 30) {
        s->bad = "bad counts in a dynamic block";
        return -1;
    }
    for (index = 0; index < ncode; index++)
        lengths[order[index]] = (short)bits(s, 3);
    for (; index < 19; index++)
        lengths[order[index]] = 0;
    if (build(&lencode, lengths, 19) != 0) {
        s->bad = "incomplete code length code";
        return -1;
    }
    index = 0;
    while (index < nlen + ndist) {
        int sym = decode(s, &lencode), len = 0, rep;
        if (sym < 0 || s->eof)
            return -1;
        if (sym < 16) {
            lengths[index++] = (short)sym;
            continue;
        }
        if (sym == 16) {
            if (index == 0) {
                s->bad = "repeat with no length before it";
                return -1;
            }
            len = lengths[index - 1];
            rep = 3 + (int)bits(s, 2);
        } else if (sym == 17) {
            rep = 3 + (int)bits(s, 3);
        } else {
            rep = 11 + (int)bits(s, 7);
        }
        if (index + rep > nlen + ndist) {
            s->bad = "too many lengths";
            return -1;
        }
        while (rep--)
            lengths[index++] = (short)len;
    }
    if (lengths[256] == 0) {
        s->bad = "no end-of-block code";
        return -1;
    }
    err = build(&lencode, lengths, nlen);
    if (err < 0 || (err > 0 && nlen - lencode.count[0] != 1)) {
        s->bad = "bad literal/length code";
        return -1;
    }
    err = build(&distcode, lengths + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - distcode.count[0] != 1)) {
        s->bad = "bad distance code";
        return -1;
    }
    return codes(s, &lencode, &distcode);
}

/* one deflate stream */
static int inflate_stream(inf_t *s)
{
    int last, rc;
    do {
        last = (int)bits(s, 1);
        switch (bits(s, 2)) {
        case 0: rc = stored(s); break;
        case 1: rc = fixed(s); break;
        case 2: rc = dynamic(s); break;
        default: s->bad = "invalid block type"; rc = -1;
        }
        if (s->eof && !s->bad)
            s->bad = "cut short";
        if (rc < 0 || s->bad)
            return -1;
    } while (!last && !s->stopped);
    return 0;
}

static uint32_t le32(inf_t *s)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v |= (uint32_t)byte_in(s) << (8 * i);
    return v;
}

int gz_read(FILE *f, gz_out_fn out, void *ctx, char **err)
{
    inf_t *s = xcalloc(1, sizeof *s);
    int members = 0, rc = 0;

    s->f = f;
    s->out = out;
    s->ctx = ctx;
    for (;;) {
        int c1 = getc(f), c2, flags;
        if (c1 == EOF && members)
            break;
        c2 = getc(f);
        if (c1 != 0x1f || c2 != 0x8b) {
            if (members)
                break; /* trailing bytes after the last member */
            *err = xstrdup("not a gzip file");
            rc = -1;
            break;
        }
        if (getc(f) != 8) {
            *err = xstrdup("unknown gzip compression method");
            rc = -1;
            break;
        }
        flags = getc(f);
        for (int i = 0; i < 6; i++)
            getc(f); /* mtime, extra flags, OS */
        if (flags & 4) {
            int xlen = getc(f);
            xlen |= getc(f) << 8;
            while (xlen-- > 0)
                getc(f);
        }
        if (flags & 8)
            while ((c1 = getc(f)) != 0 && c1 != EOF)
                ;
        if (flags & 16)
            while ((c1 = getc(f)) != 0 && c1 != EOF)
                ;
        if (flags & 2) {
            getc(f);
            getc(f);
        }
        if (feof(f)) {
            *err = xstrdup("gzip header cut short");
            rc = -1;
            break;
        }
        s->bitbuf = 0;
        s->bitcnt = 0;
        s->crc = 0;
        s->pos = s->flushed = 0;
        if (inflate_stream(s) < 0) {
            *err = xasprintf("damaged gzip data: %s", s->bad ? s->bad : "cut short");
            rc = -1;
            break;
        }
        flush(s);
        if (s->stopped) {
            rc = 1;
            break;
        }
        {
            uint32_t crc = le32(s), size = le32(s);
            if (s->eof) {
                *err = xstrdup("gzip trailer cut short");
                rc = -1;
                break;
            }
            if (crc != s->crc || size != (uint32_t)s->pos) {
                *err = xstrdup("gzip data does not match its checksum");
                rc = -1;
                break;
            }
        }
        members++;
    }
    free(s);
    return rc;
}

int gz_is(const char *path)
{
    FILE *f = fopen(path, "rb");
    int a, b;
    if (!f)
        return 0;
    a = getc(f);
    b = getc(f);
    fclose(f);
    return a == 0x1f && b == 0x8b;
}

/* ---- in memory ---- */

typedef struct {
    char *buf;
    size_t len, cap, max;
    int over;
} memout_t;

static int mem_out(void *ctx, const char *p, size_t n)
{
    memout_t *m = ctx;
    if (m->len + n > m->max) {
        m->over = 1;
        return 1;
    }
    if (m->len + n + 1 > m->cap) {
        m->cap = (m->len + n + 1) * 2;
        m->buf = xrealloc(m->buf, m->cap);
    }
    memcpy(m->buf + m->len, p, n);
    m->len += n;
    return 0;
}

int inflate_raw(const void *in, size_t n, size_t max, char **out, size_t *out_len, char **err)
{
    memout_t m = {0};
    inf_t *s;
    FILE *f;
    int rc = 0;

    *out = NULL;
    *out_len = 0;
    if (!n) {
        *err = xstrdup("empty deflate data");
        return -1;
    }
    f = fmemopen((void *)in, n, "rb");
    if (!f) {
        *err = xstrdup("out of memory");
        return -1;
    }
    m.max = max;
    s = xcalloc(1, sizeof *s);
    s->f = f;
    s->out = mem_out;
    s->ctx = &m;
    if (inflate_stream(s) < 0) {
        *err = xasprintf("damaged deflate data: %s", s->bad ? s->bad : "cut short");
        rc = -1;
    } else {
        flush(s);
        if (m.over) {
            *err = xasprintf("deflate data longer than %zu bytes", max);
            rc = -1;
        }
    }
    free(s);
    fclose(f);
    if (rc < 0) {
        free(m.buf);
        return -1;
    }
    if (!m.buf)
        m.buf = xmalloc(1);
    m.buf[m.len] = 0;
    *out = m.buf;
    *out_len = m.len;
    return 0;
}

typedef struct {
    sb_t *o;
    uint32_t buf;
    int cnt;
} bw_t;

static void putbits(bw_t *w, uint32_t v, int n)
{
    w->buf |= v << w->cnt;
    w->cnt += n;
    while (w->cnt >= 8) {
        sb_addc(w->o, (char)(w->buf & 0xff));
        w->buf >>= 8;
        w->cnt -= 8;
    }
}

/* Huffman codes go most significant bit first */
static void putcode(bw_t *w, uint32_t code, int len)
{
    uint32_t r = 0;
    for (int i = 0; i < len; i++)
        r |= ((code >> i) & 1u) << (len - 1 - i);
    putbits(w, r, len);
}

static void put_sym(bw_t *w, int sym)
{
    if (sym < 144)
        putcode(w, 0x30u + (uint32_t)sym, 8);
    else if (sym < 256)
        putcode(w, 0x190u + (uint32_t)(sym - 144), 9);
    else if (sym < 280)
        putcode(w, (uint32_t)(sym - 256), 7);
    else
        putcode(w, 0xc0u + (uint32_t)(sym - 280), 8);
}

static void put_match(bw_t *w, int len, int dist)
{
    int i;
    if (len == 258) {
        put_sym(w, 285);
    } else {
        for (i = 27; LBASE[i] > len; i--)
            ;
        put_sym(w, 257 + i);
        if (LEXT[i])
            putbits(w, (uint32_t)(len - LBASE[i]), LEXT[i]);
    }
    for (i = 29; DBASE[i] > dist; i--)
        ;
    putcode(w, (uint32_t)i, 5);
    if (DEXT[i])
        putbits(w, (uint32_t)(dist - DBASE[i]), DEXT[i]);
}

#define HBITS 15
#define CHAIN 48
#define DMAX 32768
#define MMAX 258

void deflate_raw(const void *in, size_t n, char **out, size_t *out_len)
{
    const unsigned char *p = in;
    sb_t o = {0};
    bw_t w = {&o, 0, 0};
    int *head = xmalloc(sizeof(int) << HBITS), *prev = n >= 3 ? xmalloc(sizeof(int) * n) : NULL;
    size_t i = 0;

    for (size_t k = 0; k < (1u << HBITS); k++)
        head[k] = -1;
#define HASH(q) ((((unsigned)(q)[0] << 10) ^ ((unsigned)(q)[1] << 5) ^ (q)[2]) & ((1u << HBITS) - 1))
#define INSERT(at)                                                                                                     \
    do {                                                                                                               \
        unsigned h_ = HASH(p + (at));                                                                                  \
        prev[at] = head[h_];                                                                                           \
        head[h_] = (int)(at);                                                                                          \
    } while (0)
    putbits(&w, 1, 1); /* the last block */
    putbits(&w, 1, 2); /* fixed codes */
    while (i < n) {
        int best = 0, bdist = 0;
        if (i + 3 <= n) {
            size_t lim = n - i < MMAX ? n - i : MMAX;
            int cand = head[HASH(p + i)], chain = CHAIN;
            while (cand >= 0 && i - (size_t)cand <= DMAX && chain--) {
                const unsigned char *a = p + cand, *b = p + i;
                size_t l = 0;
                if (a[best] == b[best]) /* cannot beat the best without this byte */
                    while (l < lim && a[l] == b[l])
                        l++;
                if ((int)l > best) {
                    best = (int)l;
                    bdist = (int)(i - (size_t)cand);
                    if (l == lim)
                        break;
                }
                cand = prev[cand];
            }
        }
        if (best >= 3) {
            put_match(&w, best, bdist);
            for (int k = 0; k < best; k++, i++)
                if (i + 3 <= n)
                    INSERT(i);
        } else {
            put_sym(&w, p[i]);
            if (i + 3 <= n)
                INSERT(i);
            i++;
        }
    }
#undef INSERT
#undef HASH
    put_sym(&w, 256);
    if (w.cnt)
        putbits(&w, 0, 8 - w.cnt);
    free(head);
    free(prev);
    if (o.len > n + 5 * (n / 65535 + 1)) { /* it did not shrink: stored blocks instead */
        o.len = 0;
        i = 0;
        do {
            size_t k = n - i < 65535 ? n - i : 65535;
            unsigned char hdr[5] = {i + k == n, (unsigned char)k, (unsigned char)(k >> 8), (unsigned char)~k,
                                    (unsigned char)(~k >> 8)};
            sb_addn(&o, (const char *)hdr, 5);
            sb_addn(&o, (const char *)p + i, k);
            i += k;
        } while (i < n);
    }
    *out_len = o.len;
    *out = sb_take(&o);
}
