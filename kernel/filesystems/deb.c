/* Розпаковка .deb: ar + gzip(inflate) + xz(LZMA2) + tar. Без залежностей від ядра, крім виділення памʼяті -
 * тестується на хості (DEB_HOST). */
#include <stdint.h>
#include <stddef.h>
#include "../headers/deb.h"

#ifdef DEB_HOST
#include <stdlib.h>
#define DB_ALLOC(n) malloc(n)
#define DB_FREE(p)  free(p)
#else
#include "../headers/memory.h"
#define DB_ALLOC(n) kmalloc(n)
#define DB_FREE(p)  kfree(p)
#endif

const char *deb_strerror(int rc)
{
    switch (rc) {
    case 0:           return "ok";
    case DEB_E_FORMAT: return "not a valid .deb";
    case DEB_E_UNSUP:  return "unsupported compression (zstd/bzip2): build rootfs with tools/debroot on PC";
    case DEB_E_DATA:   return "corrupted compressed data";
    case DEB_E_NOMEM:  return "out of memory";
    case DEB_E_SINK:   return "cannot write output";
    default:           return "error";
    }
}

/* ------------------------------------------------------------------ inflate (за мотивами puff.c, zlib) */

struct infl {
    const uint8_t *in;
    uint32_t       in_len, in_pos;
    uint32_t       bitbuf;
    int            bitcnt;
    uint8_t       *out;
    uint32_t       out_cap, out_pos;
};

struct huff {
    uint16_t count[16];
    uint16_t symbol[288];
};

static int get_bits(struct infl *s, int need)
{
    uint32_t val = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_len)
            return -1;
        val |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = val >> need;
    s->bitcnt -= need;
    return (int)(val & ((1u << need) - 1));
}

static int huff_build(struct huff *h, const uint16_t *length, int n)
{
    uint16_t offs[16];
    for (int len = 0; len < 16; len++)
        h->count[len] = 0;
    for (int sym = 0; sym < n; sym++)
        h->count[length[sym]]++;
    if (h->count[0] == n)
        return 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++)
        offs[len + 1] = (uint16_t)(offs[len] + h->count[len]);
    for (int sym = 0; sym < n; sym++)
        if (length[sym])
            h->symbol[offs[length[sym]]++] = (uint16_t)sym;
    return left;
}

static int huff_decode(struct infl *s, const struct huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        int b = get_bits(s, 1);
        if (b < 0)
            return -1;
        code |= b;
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -2;
}

static const uint16_t lens[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint16_t lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t dists[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint16_t dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static int codes(struct infl *s, const struct huff *lc, const struct huff *dc)
{
    for (;;) {
        int sym = huff_decode(s, lc);
        if (sym < 0)
            return DEB_E_DATA;
        if (sym < 256) {
            if (s->out_pos >= s->out_cap)
                return DEB_E_DATA;
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29)
                return DEB_E_DATA;
            int e = get_bits(s, lext[sym]);
            if (e < 0)
                return DEB_E_DATA;
            uint32_t len = lens[sym] + (uint32_t)e;
            int ds = huff_decode(s, dc);
            if (ds < 0 || ds >= 30)
                return DEB_E_DATA;
            e = get_bits(s, dext[ds]);
            if (e < 0)
                return DEB_E_DATA;
            uint32_t dist = dists[ds] + (uint32_t)e;
            if (dist > s->out_pos || len > s->out_cap - s->out_pos)
                return DEB_E_DATA;
            for (uint32_t i = 0; i < len; i++, s->out_pos++)
                s->out[s->out_pos] = s->out[s->out_pos - dist];
        }
    }
}

static int fixed_block(struct infl *s)
{
    static struct huff lc, dc;
    static int built;
    if (!built) {
        uint16_t l[288];
        int i = 0;
        for (; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        huff_build(&lc, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        huff_build(&dc, l, 30);
        built = 1;
    }
    return codes(s, &lc, &dc);
}

static int dynamic_block(struct infl *s)
{
    static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    uint16_t length[320];
    struct huff lc, dc;

    int nlen = get_bits(s, 5), ndist = get_bits(s, 5), ncode = get_bits(s, 4);
    if (nlen < 0 || ndist < 0 || ncode < 0)
        return DEB_E_DATA;
    nlen += 257; ndist += 1; ncode += 4;
    if (nlen > 286 || ndist > 30)
        return DEB_E_DATA;

    int idx;
    for (idx = 0; idx < ncode; idx++) {
        int b = get_bits(s, 3);
        if (b < 0) return DEB_E_DATA;
        length[order[idx]] = (uint16_t)b;
    }
    for (; idx < 19; idx++)
        length[order[idx]] = 0;
    if (huff_build(&lc, length, 19) != 0)
        return DEB_E_DATA;

    idx = 0;
    while (idx < nlen + ndist) {
        int sym = huff_decode(s, &lc);
        if (sym < 0)
            return DEB_E_DATA;
        if (sym < 16) {
            length[idx++] = (uint16_t)sym;
        } else {
            int prev = 0, rep;
            if (sym == 16) {
                if (idx == 0) return DEB_E_DATA;
                prev = length[idx - 1];
                rep = get_bits(s, 2);
                if (rep < 0) return DEB_E_DATA;
                rep += 3;
            } else if (sym == 17) {
                rep = get_bits(s, 3);
                if (rep < 0) return DEB_E_DATA;
                rep += 3;
            } else {
                rep = get_bits(s, 7);
                if (rep < 0) return DEB_E_DATA;
                rep += 11;
            }
            if (idx + rep > nlen + ndist)
                return DEB_E_DATA;
            while (rep--)
                length[idx++] = (uint16_t)prev;
        }
    }
    if (length[256] == 0)
        return DEB_E_DATA;
    int err = huff_build(&lc, length, nlen);
    if (err < 0 || (err > 0 && nlen - lc.count[0] != 1))
        return DEB_E_DATA;
    err = huff_build(&dc, length + nlen, ndist);
    if (err < 0 || (err > 0 && ndist - dc.count[0] != 1))
        return DEB_E_DATA;
    return codes(s, &lc, &dc);
}

int deb_inflate(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap)
{
    struct infl s;
    s.in = src; s.in_len = n; s.in_pos = 0; s.bitbuf = 0; s.bitcnt = 0;
    s.out = dst; s.out_cap = cap; s.out_pos = 0;

    int last;
    do {
        last = get_bits(&s, 1);
        int type = get_bits(&s, 2);
        if (last < 0 || type < 0)
            return DEB_E_DATA;
        int err;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.in_pos + 4 > s.in_len)
                return DEB_E_DATA;
            uint32_t len = s.in[s.in_pos] | ((uint32_t)s.in[s.in_pos + 1] << 8);
            uint32_t nlen = s.in[s.in_pos + 2] | ((uint32_t)s.in[s.in_pos + 3] << 8);
            s.in_pos += 4;
            if ((len ^ 0xFFFFu) != nlen || s.in_pos + len > s.in_len || len > s.out_cap - s.out_pos)
                return DEB_E_DATA;
            for (uint32_t i = 0; i < len; i++)
                s.out[s.out_pos++] = s.in[s.in_pos++];
            err = 0;
        } else if (type == 1) {
            err = fixed_block(&s);
        } else if (type == 2) {
            err = dynamic_block(&s);
        } else {
            return DEB_E_DATA;
        }
        if (err)
            return err;
    } while (!last);
    return (int)s.out_pos;
}

static int gz_header(const uint8_t *src, uint32_t n, uint32_t *off)
{
    if (n < 18 || src[0] != 0x1F || src[1] != 0x8B || src[2] != 8)
        return DEB_E_FORMAT;
    uint8_t flg = src[3];
    uint32_t p = 10;
    if (flg & 4) {
        if (p + 2 > n) return DEB_E_FORMAT;
        p += 2 + (src[p] | ((uint32_t)src[p + 1] << 8));
    }
    if (flg & 8)  { while (p < n && src[p]) p++; p++; }
    if (flg & 16) { while (p < n && src[p]) p++; p++; }
    if (flg & 2)  p += 2;
    if (p + 8 > n)
        return DEB_E_FORMAT;
    *off = p;
    return 0;
}

int deb_gz_size(const uint8_t *src, uint32_t n, uint32_t *out_size)
{
    uint32_t off;
    int rc = gz_header(src, n, &off);
    if (rc)
        return rc;
    *out_size = src[n - 4] | ((uint32_t)src[n - 3] << 8) | ((uint32_t)src[n - 2] << 16) | ((uint32_t)src[n - 1] << 24);
    return 0;
}

int deb_gunzip(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap)
{
    uint32_t off;
    int rc = gz_header(src, n, &off);
    if (rc)
        return rc;
    return deb_inflate(src + off, n - off - 8, dst, cap);
}

/* ------------------------------------------------------------------ xz / LZMA2 */

#define LZ_STATES 12
#define LZ_POS_MAX 16

struct lzlen {
    uint16_t choice, choice2;
    uint16_t low[LZ_POS_MAX][8];
    uint16_t mid[LZ_POS_MAX][8];
    uint16_t high[256];
};

struct lzma {
    /* range decoder */
    const uint8_t *in, *in_end;
    uint32_t range, code;
    int      err;
    /* вихід: сам є словником */
    uint8_t *out;
    uint32_t out_cap, pos, dict_start;
    /* модель */
    uint32_t lc, lp, pb;
    uint32_t state, rep0, rep1, rep2, rep3;
    uint16_t is_match[LZ_STATES][LZ_POS_MAX];
    uint16_t is_rep[LZ_STATES], is_rep0[LZ_STATES], is_rep1[LZ_STATES], is_rep2[LZ_STATES];
    uint16_t is_rep0_long[LZ_STATES][LZ_POS_MAX];
    uint16_t pos_slot[4][64];
    uint16_t spec_pos[115];
    uint16_t align[16];
    struct lzlen mlen, rlen;
    uint16_t literal[0x300 << 4];
};

static inline uint32_t rc_byte(struct lzma *z)
{
    if (z->in >= z->in_end) {
        z->err = 1;
        return 0;
    }
    return *z->in++;
}

static inline void rc_norm(struct lzma *z)
{
    if (z->range < (1u << 24)) {
        z->range <<= 8;
        z->code = (z->code << 8) | rc_byte(z);
    }
}

static inline int rc_bit(struct lzma *z, uint16_t *p)
{
    rc_norm(z);
    uint32_t bound = (z->range >> 11) * *p;
    if (z->code < bound) {
        z->range = bound;
        *p = (uint16_t)(*p + ((2048 - *p) >> 5));
        return 0;
    }
    z->range -= bound;
    z->code -= bound;
    *p = (uint16_t)(*p - (*p >> 5));
    return 1;
}

static uint32_t rc_direct(struct lzma *z, int n)
{
    uint32_t r = 0;
    while (n--) {
        rc_norm(z);
        z->range >>= 1;
        uint32_t b = 0;
        if (z->code >= z->range) {
            z->code -= z->range;
            b = 1;
        }
        r = (r << 1) | b;
    }
    return r;
}

static uint32_t bittree(struct lzma *z, uint16_t *probs, int nbits)
{
    uint32_t m = 1;
    for (int i = 0; i < nbits; i++)
        m = (m << 1) | (uint32_t)rc_bit(z, &probs[m]);
    return m - (1u << nbits);
}

static uint32_t bittree_rev(struct lzma *z, uint16_t *probs, int nbits)
{
    uint32_t m = 1, sym = 0;
    for (int i = 0; i < nbits; i++) {
        uint32_t b = (uint32_t)rc_bit(z, &probs[m]);
        m = (m << 1) | b;
        sym |= b << i;
    }
    return sym;
}

static uint32_t lz_len(struct lzma *z, struct lzlen *l, uint32_t pos_state)
{
    if (!rc_bit(z, &l->choice))
        return bittree(z, l->low[pos_state], 3);
    if (!rc_bit(z, &l->choice2))
        return 8 + bittree(z, l->mid[pos_state], 3);
    return 16 + bittree(z, l->high, 8);
}

static void lz_reset_state(struct lzma *z)
{
    uint16_t *p;
    uint32_t n;
    z->state = 0;
    z->rep0 = z->rep1 = z->rep2 = z->rep3 = 0;
    p = (uint16_t *)&z->is_match;  n = sizeof(z->is_match) / 2;  while (n--) *p++ = 1024;
    p = z->is_rep;  for (int i = 0; i < LZ_STATES; i++) { z->is_rep[i] = z->is_rep0[i] = z->is_rep1[i] = z->is_rep2[i] = 1024; }
    p = (uint16_t *)&z->is_rep0_long; n = sizeof(z->is_rep0_long) / 2; while (n--) *p++ = 1024;
    p = (uint16_t *)&z->pos_slot; n = sizeof(z->pos_slot) / 2; while (n--) *p++ = 1024;
    p = z->spec_pos; n = sizeof(z->spec_pos) / 2; while (n--) *p++ = 1024;
    p = z->align; n = 16; while (n--) *p++ = 1024;
    struct lzlen *ls[2] = { &z->mlen, &z->rlen };
    for (int k = 0; k < 2; k++) {
        p = (uint16_t *)ls[k]; n = sizeof(struct lzlen) / 2; while (n--) *p++ = 1024;
    }
    p = z->literal; n = 0x300u << (z->lc + z->lp); while (n--) *p++ = 1024;
}

static int lz_props(struct lzma *z, uint32_t d)
{
    if (d >= 225)
        return -1;
    z->lc = d % 9; d /= 9;
    z->lp = d % 5;
    z->pb = d / 5;
    return (z->lc + z->lp > 4) ? -1 : 0;
}

/* декодує LZMA-символи, доки pos не дійде до end; 0 ok */
static int lz_decode(struct lzma *z, uint32_t end)
{
    uint32_t pb_mask = (1u << z->pb) - 1, lp_mask = (1u << z->lp) - 1;

    while (z->pos < end) {
        if (z->err)
            return -1;
        uint32_t rel = z->pos - z->dict_start;
        uint32_t ps = rel & pb_mask;
        uint32_t st = z->state;

        if (!rc_bit(z, &z->is_match[st][ps])) {
            /* літерал */
            uint32_t prev = rel ? z->out[z->pos - 1] : 0;
            uint16_t *pr = z->literal + 0x300u * (((rel & lp_mask) << z->lc) + (prev >> (8 - z->lc)));
            uint32_t sym = 1;
            if (st >= 7) {
                if (z->rep0 + 1 > rel)
                    return -1;
                uint32_t mb = z->out[z->pos - z->rep0 - 1], offs = 0x100;
                do {
                    mb <<= 1;
                    uint32_t bit = mb & offs;
                    int b = rc_bit(z, &pr[offs + bit + sym]);
                    sym = (sym << 1) | (uint32_t)b;
                    if (b) offs &= bit; else offs &= ~bit;
                } while (sym < 0x100);
            } else {
                do {
                    sym = (sym << 1) | (uint32_t)rc_bit(z, &pr[sym]);
                } while (sym < 0x100);
            }
            z->out[z->pos++] = (uint8_t)sym;
            z->state = st < 4 ? 0 : st < 10 ? st - 3 : st - 6;
            continue;
        }

        uint32_t len;
        if (!rc_bit(z, &z->is_rep[st])) {
            z->rep3 = z->rep2; z->rep2 = z->rep1; z->rep1 = z->rep0;
            len = lz_len(z, &z->mlen, ps);
            z->state = st < 7 ? 7 : 10;

            uint32_t ls = len < 4 ? len : 3;
            uint32_t slot = bittree(z, z->pos_slot[ls], 6);
            uint32_t dist;
            if (slot < 4) {
                dist = slot;
            } else {
                int nb = (int)(slot >> 1) - 1;
                dist = (2u | (slot & 1)) << nb;
                if (slot < 14)
                    dist += bittree_rev(z, z->spec_pos + dist - slot - 1, nb);
                else {
                    dist += rc_direct(z, nb - 4) << 4;
                    dist += bittree_rev(z, z->align, 4);
                }
            }
            if (dist == 0xFFFFFFFFu)
                return -1;                       /* маркер кінця: в LZMA2 не буває */
            z->rep0 = dist;
        } else {
            if (rel == 0)
                return -1;
            if (!rc_bit(z, &z->is_rep0[st])) {
                if (!rc_bit(z, &z->is_rep0_long[st][ps])) {
                    if (z->rep0 + 1 > rel)
                        return -1;
                    z->state = st < 7 ? 9 : 11;
                    z->out[z->pos] = z->out[z->pos - z->rep0 - 1];
                    z->pos++;
                    continue;
                }
            } else {
                uint32_t d;
                if (!rc_bit(z, &z->is_rep1[st])) {
                    d = z->rep1;
                } else {
                    if (!rc_bit(z, &z->is_rep2[st])) {
                        d = z->rep2;
                    } else {
                        d = z->rep3;
                        z->rep3 = z->rep2;
                    }
                    z->rep2 = z->rep1;
                }
                z->rep1 = z->rep0;
                z->rep0 = d;
            }
            len = lz_len(z, &z->rlen, ps);
            z->state = st < 7 ? 8 : 11;
        }

        len += 2;
        if (z->rep0 + 1 > z->pos - z->dict_start || len > end - z->pos)
            return -1;
        for (uint32_t i = 0; i < len; i++, z->pos++)
            z->out[z->pos] = z->out[z->pos - z->rep0 - 1];
    }
    return z->err ? -1 : 0;
}

/* LZMA2-потік блоку: повертає кількість спожитих вхідних байтів (включно з 0x00-термінатором) або < 0 */
static int lzma2_block(struct lzma *z, const uint8_t *in, uint32_t n, int *need_props)
{
    uint32_t ip = 0;
    for (;;) {
        if (ip >= n)
            return -1;
        uint8_t c = in[ip++];
        if (c == 0)
            return (int)ip;

        if (c == 1 || c == 2) {
            if (ip + 2 > n) return -1;
            uint32_t sz = (((uint32_t)in[ip] << 8) | in[ip + 1]) + 1;
            ip += 2;
            if (c == 1) { z->dict_start = z->pos; *need_props = 1; }
            if (ip + sz > n || sz > z->out_cap - z->pos) return -1;
            for (uint32_t i = 0; i < sz; i++)
                z->out[z->pos++] = in[ip++];
            continue;
        }
        if (c < 0x80)
            return -1;

        if (ip + 4 > n) return -1;
        uint32_t usz = (((uint32_t)(c & 0x1F)) << 16) + ((uint32_t)in[ip] << 8) + in[ip + 1] + 1;
        uint32_t psz = ((uint32_t)in[ip + 2] << 8) + in[ip + 3] + 1;
        ip += 4;

        int mode = (c >> 5) & 3;                     /* 0 нічого, 1 стан, 2 стан+props, 3 все + словник */
        if (mode == 3) { z->dict_start = z->pos; }
        if (mode >= 2) {
            if (ip >= n) return -1;
            if (lz_props(z, in[ip++]) != 0) return -1;
            *need_props = 0;
        } else if (*need_props) {
            return -1;
        }
        if (mode >= 1)
            lz_reset_state(z);

        if (ip + psz > n || usz > z->out_cap - z->pos || psz < 5)
            return -1;

        z->in = in + ip;
        z->in_end = in + ip + psz;
        z->err = 0;
        if (rc_byte(z) != 0)
            return -1;
        z->code = 0;
        for (int i = 0; i < 4; i++)
            z->code = (z->code << 8) | rc_byte(z);
        z->range = 0xFFFFFFFFu;

        if (lz_decode(z, z->pos + usz) != 0)
            return -1;
        ip += psz;
    }
}

static int xz_varint(const uint8_t *p, uint32_t n, uint32_t *pos, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 5; i++) {
        if (*pos >= n)
            return -1;
        uint8_t b = p[(*pos)++];
        v |= (uint32_t)(b & 0x7F) << (7 * i);
        if (!(b & 0x80)) {
            *out = v;
            return 0;
        }
    }
    return -1;
}

static const uint8_t xz_magic[6] = { 0xFD, '7', 'z', 'X', 'Z', 0x00 };

int deb_xz_size(const uint8_t *src, uint32_t n, uint32_t *out_size)
{
    if (n < 32)
        return DEB_E_FORMAT;
    for (int i = 0; i < 6; i++)
        if (src[i] != xz_magic[i])
            return DEB_E_FORMAT;
    if (src[n - 2] != 'Y' || src[n - 1] != 'Z')
        return DEB_E_FORMAT;
    uint32_t back = (src[n - 8] | ((uint32_t)src[n - 7] << 8) | ((uint32_t)src[n - 6] << 16) | ((uint32_t)src[n - 5] << 24));
    back = (back + 1) * 4;
    if (back + 12 > n - 12)
        return DEB_E_FORMAT;
    uint32_t pos = n - 12 - back;
    if (src[pos++] != 0)
        return DEB_E_FORMAT;
    uint32_t nrec, total = 0;
    if (xz_varint(src, n, &pos, &nrec))
        return DEB_E_FORMAT;
    for (uint32_t i = 0; i < nrec; i++) {
        uint32_t unpadded, usz;
        if (xz_varint(src, n, &pos, &unpadded) || xz_varint(src, n, &pos, &usz))
            return DEB_E_FORMAT;
        total += usz;
    }
    *out_size = total;
    return 0;
}

int deb_unxz(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap)
{
    if (n < 24)
        return DEB_E_FORMAT;
    for (int i = 0; i < 6; i++)
        if (src[i] != xz_magic[i])
            return DEB_E_FORMAT;
    uint32_t check;
    switch (src[7] & 0x0F) {
    case 0:  check = 0;  break;
    case 1:  check = 4;  break;
    case 4:  check = 8;  break;
    case 10: check = 32; break;
    default: return DEB_E_UNSUP;
    }

    struct lzma *z = (struct lzma *)DB_ALLOC(sizeof(struct lzma));
    if (!z)
        return DEB_E_NOMEM;
    z->out = dst; z->out_cap = cap; z->pos = 0; z->dict_start = 0; z->err = 0;
    z->lc = z->lp = z->pb = 0;

    uint32_t p = 12;
    int need_props = 1, rc = DEB_E_DATA;
    for (;;) {
        if (p >= n)
            break;
        if (src[p] == 0) {                       /* індекс: усі блоки прочитано */
            rc = (int)z->pos;
            break;
        }
        uint32_t hsz = ((uint32_t)src[p] + 1) * 4;
        if (p + hsz > n || hsz < 8)
            break;
        uint8_t flags = src[p + 1];
        uint32_t q = p + 2, tmp;
        if (flags & 0x40) { if (xz_varint(src, p + hsz, &q, &tmp)) break; }
        if (flags & 0x80) { if (xz_varint(src, p + hsz, &q, &tmp)) break; }
        if ((flags & 3) != 0) { rc = DEB_E_UNSUP; break; }          /* лише один фільтр */
        uint32_t fid, psz;
        if (xz_varint(src, p + hsz, &q, &fid) || xz_varint(src, p + hsz, &q, &psz))
            break;
        if (fid != 0x21) { rc = DEB_E_UNSUP; break; }               /* не LZMA2 (напр. BCJ) */
        p += hsz;

        int used = lzma2_block(z, src + p, n - p, &need_props);
        if (used < 0)
            break;
        p += (uint32_t)used;
        p = (p + 3) & ~3u;
        p += check;
    }
    DB_FREE(z);
    return rc;
}

/* ------------------------------------------------------------------ ar + tar */

static uint32_t sl(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }

static int starts_with(const char *s, const char *p)
{
    while (*p) { if (*s++ != *p++) return 0; }
    return 1;
}

static uint32_t parse_dec(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n && p[i] == ' '; i++)
        ;
    for (int i = 0; i < n; i++) {
        if (p[i] >= '0' && p[i] <= '9')
            v = v * 10 + (uint32_t)(p[i] - '0');
        else if (p[i] != ' ')
            break;
    }
    return v;
}

static uint32_t tar_oct(const uint8_t *p, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++)
        v = v * 8 + (uint32_t)(p[i] - '0');
    return v;
}

static uint32_t tar_flen(const uint8_t *p, int max)
{
    uint32_t n = 0;
    while ((int)n < max && p[n])
        n++;
    return n;
}

/* нормалізація шляху: без "./" спереду, без "/" на початку й вкінці, без "//" */
static void norm_path(const char *raw, char *out, uint32_t max)
{
    uint32_t o = 0, i = 0;
    for (;;) {
        while (raw[i] == '/') i++;
        if (raw[i] == '.' && (raw[i + 1] == '/' || raw[i + 1] == 0)) { i++; continue; }
        break;
    }
    for (; raw[i] && o + 1 < max; i++) {
        if (raw[i] == '/' && (o == 0 || out[o - 1] == '/'))
            continue;
        out[o++] = raw[i];
    }
    while (o && out[o - 1] == '/')
        o--;
    out[o] = 0;
}

static int untar(const uint8_t *tar, uint32_t size, const deb_sink_t *sink, void *ctx, deb_stats_t *st)
{
    char name[1100], link[1100], tmp[1100];
    char gname[1100], glink[1100];
    int have_gname = 0, have_glink = 0;
    uint32_t off = 0;

    while (off + 512 <= size) {
        const uint8_t *h = tar + off;
        if (h[0] == 0)
            break;
        uint32_t fsz = tar_oct(h + 124, 12);
        uint8_t t = h[156];
        uint32_t data_off = off + 512;
        uint32_t adv = 512 + ((fsz + 511u) & ~511u);
        if (adv < 512 || off + adv > size || off + adv < off)
            return DEB_E_FORMAT;

        if (t == 'L' || t == 'K') {                 /* GNU довге імʼя / довге посилання */
            uint32_t l = fsz < sizeof(gname) - 1 ? fsz : (uint32_t)sizeof(gname) - 1;
            char *dst = t == 'L' ? gname : glink;
            for (uint32_t i = 0; i < l; i++)
                dst[i] = (char)tar[data_off + i];
            dst[l] = 0;
            if (t == 'L') have_gname = 1; else have_glink = 1;
            off += adv;
            continue;
        }
        if (t == 'x' || t == 'g') {                 /* pax: рядки "len key=value\n" */
            if (t == 'x') {
                uint32_t p = data_off, end = data_off + fsz;
                while (p < end) {
                    uint32_t rl = 0, q = p;
                    while (q < end && tar[q] >= '0' && tar[q] <= '9') rl = rl * 10 + (tar[q++] - '0');
                    if (q >= end || tar[q] != ' ' || rl == 0 || p + rl > end) break;
                    q++;
                    uint32_t kv_end = p + rl - 1;
                    const uint8_t *kv = tar + q;
                    uint32_t kl = kv_end - q;
                    if (kl > 5 && kv[0] == 'p' && kv[1] == 'a' && kv[2] == 't' && kv[3] == 'h' && kv[4] == '=') {
                        uint32_t l = kl - 5 < sizeof(gname) - 1 ? kl - 5 : (uint32_t)sizeof(gname) - 1;
                        for (uint32_t i = 0; i < l; i++) gname[i] = (char)kv[5 + i];
                        gname[l] = 0; have_gname = 1;
                    } else if (kl > 9 && starts_with((const char *)kv, "linkpath=")) {
                        uint32_t l = kl - 9 < sizeof(glink) - 1 ? kl - 9 : (uint32_t)sizeof(glink) - 1;
                        for (uint32_t i = 0; i < l; i++) glink[i] = (char)kv[9 + i];
                        glink[l] = 0; have_glink = 1;
                    }
                    p += rl;
                }
            }
            off += adv;
            continue;
        }

        /* імʼя */
        if (have_gname) {
            norm_path(gname, name, sizeof(name));
        } else {
            uint32_t pl = 0, k = 0;
            if (h[257] == 'u' && h[258] == 's' && h[259] == 't' && h[260] == 'a' && h[261] == 'r')
                pl = tar_flen(h + 345, 155);
            if (pl) {
                for (uint32_t i = 0; i < pl; i++) tmp[k++] = (char)h[345 + i];
                tmp[k++] = '/';
            }
            uint32_t nl = tar_flen(h, 100);
            for (uint32_t i = 0; i < nl; i++) tmp[k++] = (char)h[i];
            tmp[k] = 0;
            norm_path(tmp, name, sizeof(name));
        }
        if (have_glink) {
            uint32_t i = 0;
            while (glink[i] && i < sizeof(link) - 1) { link[i] = glink[i]; i++; }
            link[i] = 0;
        } else {
            uint32_t ll = tar_flen(h + 157, 100);
            for (uint32_t i = 0; i < ll; i++) link[i] = (char)h[157 + i];
            link[ll] = 0;
        }
        have_gname = have_glink = 0;

        uint32_t mode = tar_oct(h + 100, 8) & 07777;
        if (name[0]) {
            int rc = 0;
            if (t == '0' || t == 0 || t == '7') {
                rc = sink->file(ctx, name, tar + data_off, fsz, mode);
                st->files++;
                st->bytes += fsz;
            } else if (t == '5') {
                rc = sink->dir(ctx, name, mode);
                st->dirs++;
            } else if (t == '2' || t == '1') {
                if (sink->link)
                    rc = sink->link(ctx, name, link);
                st->links++;
            }
            if (rc < 0)
                return DEB_E_SINK;
        }
        off += adv;
    }
    return 0;
}

int deb_unpack(const uint8_t *deb, uint32_t size, const deb_sink_t *sink, void *ctx, deb_stats_t *st)
{
    deb_stats_t local;
    if (!st)
        st = &local;
    st->files = st->dirs = st->links = st->bytes = 0;
    st->compression[0] = 0;

    if (size < 8 + 60 || deb[0] != '!' || deb[1] != '<' || deb[2] != 'a' || deb[3] != 'r' ||
        deb[4] != 'c' || deb[5] != 'h' || deb[6] != '>' || deb[7] != '\n')
        return DEB_E_FORMAT;

    uint32_t pos = 8;
    const uint8_t *data = NULL;
    uint32_t dlen = 0;
    char dname[24] = {0};

    while (pos + 60 <= size) {
        const uint8_t *h = deb + pos;
        if (h[58] != '`' || h[59] != '\n')
            return DEB_E_FORMAT;
        uint32_t msz = parse_dec(h + 48, 10);
        char nm[17];
        int k = 0;
        for (; k < 16 && h[k] != ' ' && h[k] != '/'; k++)
            nm[k] = (char)h[k];
        nm[k] = 0;
        pos += 60;
        if (pos + msz > size || pos + msz < pos)
            return DEB_E_FORMAT;
        if (starts_with(nm, "data.tar")) {
            data = deb + pos;
            dlen = msz;
            for (int i = 0; i < 23 && nm[i]; i++) { dname[i] = nm[i]; dname[i + 1] = 0; }
            break;
        }
        pos += msz + (msz & 1);
    }
    if (!data)
        return DEB_E_FORMAT;

    const uint8_t *tar;
    uint8_t *buf = NULL;
    uint32_t tlen;
    int rc;

    if (sl(dname) == 8) {                            /* "data.tar" без стиснення */
        tar = data; tlen = dlen;
        st->compression[0] = 't'; st->compression[1] = 'a'; st->compression[2] = 'r'; st->compression[3] = 0;
    } else if (starts_with(dname, "data.tar.gz")) {
        uint32_t usz;
        if ((rc = deb_gz_size(data, dlen, &usz)) != 0) return rc;
        buf = (uint8_t *)DB_ALLOC(usz ? usz : 1);
        if (!buf) return DEB_E_NOMEM;
        int got = deb_gunzip(data, dlen, buf, usz);
        if (got < 0) { DB_FREE(buf); return got; }
        tar = buf; tlen = (uint32_t)got;
        st->compression[0] = 'g'; st->compression[1] = 'z'; st->compression[2] = 0;
    } else if (starts_with(dname, "data.tar.xz")) {
        uint32_t usz;
        if ((rc = deb_xz_size(data, dlen, &usz)) != 0) return rc;
        buf = (uint8_t *)DB_ALLOC(usz ? usz : 1);
        if (!buf) return DEB_E_NOMEM;
        int got = deb_unxz(data, dlen, buf, usz);
        if (got < 0) { DB_FREE(buf); return got; }
        tar = buf; tlen = (uint32_t)got;
        st->compression[0] = 'x'; st->compression[1] = 'z'; st->compression[2] = 0;
    } else {
        return DEB_E_UNSUP;
    }

    rc = untar(tar, tlen, sink, ctx, st);
    if (buf)
        DB_FREE(buf);
    return rc;
}
