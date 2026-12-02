#ifndef USB_NET_PROTO_H
#define USB_NET_PROTO_H
/* Pure protocol helpers for USB tethering: RNDIS (Android default) and CDC-ECM. No hardware access, no libc. */
#include <stdint.h>

enum { UN_KIND_NONE = 0, UN_KIND_RNDIS = 1, UN_KIND_ECM = 2, UN_KIND_NCM = 3 /* recognised, not supported */ };

#define RNDIS_PACKET_MSG        0x00000001u
#define RNDIS_INITIALIZE_MSG    0x00000002u
#define RNDIS_QUERY_MSG         0x00000004u
#define RNDIS_SET_MSG           0x00000005u
#define RNDIS_INITIALIZE_CMPLT  0x80000002u
#define RNDIS_QUERY_CMPLT       0x80000004u
#define RNDIS_SET_CMPLT         0x80000005u
#define OID_802_3_PERMANENT_ADDRESS  0x01010101u
#define OID_802_3_CURRENT_ADDRESS    0x01010102u
#define OID_GEN_CURRENT_PACKET_FILTER 0x0001010Eu
#define RNDIS_HDR_LEN 44u

static inline uint32_t un_le32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline void un_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline void un_zero(uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) p[i] = 0; }
static inline void un_copy(uint8_t *d, const uint8_t *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) d[i] = s[i]; }

/* ---- RNDIS control messages ---- */
static inline uint32_t rndis_make_init(uint8_t *o, uint32_t id) {
    un_put32(o, RNDIS_INITIALIZE_MSG); un_put32(o + 4, 24); un_put32(o + 8, id);
    un_put32(o + 12, 1); un_put32(o + 16, 0); un_put32(o + 20, 0x4000);
    return 24;
}
static inline uint32_t rndis_make_query(uint8_t *o, uint32_t id, uint32_t oid) {
    un_zero(o, 28);
    un_put32(o, RNDIS_QUERY_MSG); un_put32(o + 4, 28); un_put32(o + 8, id);
    un_put32(o + 12, oid); un_put32(o + 16, 0); un_put32(o + 20, 20);
    return 28;
}
static inline uint32_t rndis_make_set(uint8_t *o, uint32_t id, uint32_t oid, uint32_t val) {
    un_zero(o, 32);
    un_put32(o, RNDIS_SET_MSG); un_put32(o + 4, 32); un_put32(o + 8, id);
    un_put32(o + 12, oid); un_put32(o + 16, 4); un_put32(o + 20, 20);
    un_put32(o + 28, val);
    return 32;
}
/* completion message: 1 if it is `type` for request `id`; status filled in */
static inline int rndis_is_cmplt(const uint8_t *m, uint32_t n, uint32_t type, uint32_t id, uint32_t *status) {
    if (n < 16 || un_le32(m) != type || un_le32(m + 8) != id) return 0;
    if (status) *status = un_le32(m + 12);
    return 1;
}
/* data of a QUERY completion: pointer + length, or 0 */
static inline int rndis_query_data(const uint8_t *m, uint32_t n, const uint8_t **data, uint32_t *dlen) {
    if (n < 24) return 0;
    uint32_t len = un_le32(m + 16), off = un_le32(m + 20);
    if (off > n || 8 + off + len > n || len == 0) return 0;
    *data = m + 8 + off; *dlen = len;
    return 1;
}

/* ---- RNDIS data path ---- */
static inline uint32_t rndis_wrap(uint8_t *out, const uint8_t *frame, uint32_t len) {
    un_zero(out, RNDIS_HDR_LEN);
    un_put32(out, RNDIS_PACKET_MSG); un_put32(out + 4, RNDIS_HDR_LEN + len);
    un_put32(out + 8, 36); un_put32(out + 12, len);
    un_copy(out + RNDIS_HDR_LEN, frame, len);
    return RNDIS_HDR_LEN + len;
}
/* One message from buf[off..n): 1 = Ethernet frame found (frame/flen set, *used = message length),
 * 2 = another message type skipped, 0 = incomplete, -1 = garbage (drop the rest) */
static inline int rndis_next(const uint8_t *buf, uint32_t n, uint32_t off, uint32_t *used, const uint8_t **frame, uint32_t *flen) {
    if (n < off + 8) return 0;
    uint32_t type = un_le32(buf + off), mlen = un_le32(buf + off + 4);
    if (mlen < 8 || mlen > 8192) return -1;
    if (off + mlen > n) return 0;
    *used = mlen;
    if (type != RNDIS_PACKET_MSG) return 2;
    if (mlen < RNDIS_HDR_LEN) return -1;
    uint32_t doff = un_le32(buf + off + 8), dlen = un_le32(buf + off + 12);
    if (8 + doff + dlen > mlen || dlen < 14) return -1;
    *frame = buf + off + 8 + doff; *flen = dlen;
    return 1;
}

/* ---- descriptors ---- */
typedef struct {
    int kind;                        /* UN_KIND_* */
    uint8_t cfg_value, ctrl_if, data_if, data_alt, imac;
    uint8_t in_ep, out_ep, in_burst, out_burst;
    uint16_t in_mps, out_mps;
} un_cfg_t;

typedef struct {
    uint8_t num, alt, cls, sub, proto, imac, union_slave;
    uint8_t in_ep, out_ep, in_burst, out_burst;
    uint16_t in_mps, out_mps;
} un_if_t;

#define UN_MAX_IF 16

/* Walks a configuration descriptor and picks an RNDIS or CDC-ECM function. Returns the kind (UN_KIND_NONE if none). */
static inline int un_parse_config(const uint8_t *cfg, uint32_t total, un_cfg_t *o) {
    un_if_t t[UN_MAX_IF]; int n = 0, last_in = -1;
    for (int i = 0; i < UN_MAX_IF; i++) un_zero((uint8_t *)&t[i], sizeof t[i]);
    un_zero((uint8_t *)o, sizeof *o);
    if (total < 9) return UN_KIND_NONE;
    o->cfg_value = cfg[5];
    for (uint32_t off = cfg[0]; off + 2 <= total; ) {
        uint32_t len = cfg[off], type = cfg[off + 1];
        if (len < 2 || off + len > total) break;
        if (type == 4 && len >= 9) {
            if (n < UN_MAX_IF) {
                un_if_t *f = &t[n++];
                f->num = cfg[off + 2]; f->alt = cfg[off + 3]; f->cls = cfg[off + 5]; f->sub = cfg[off + 6]; f->proto = cfg[off + 7];
            }
            last_in = -1;
        } else if (type == 5 && len >= 7 && n > 0 && n <= UN_MAX_IF) {
            un_if_t *f = &t[n - 1];
            uint8_t addr = cfg[off + 2], attr = cfg[off + 3];
            uint16_t mps = (uint16_t)((cfg[off + 4] | (cfg[off + 5] << 8)) & 0x7FF);
            if ((attr & 3) == 2) {
                if (addr & 0x80) { f->in_ep = addr; f->in_mps = mps; last_in = 1; }
                else { f->out_ep = addr; f->out_mps = mps; last_in = 0; }
            } else last_in = -1;
        } else if (type == 0x30 && len >= 6 && n > 0) {
            un_if_t *f = &t[n - 1];
            if (last_in == 1) f->in_burst = cfg[off + 2]; else if (last_in == 0) f->out_burst = cfg[off + 2];
        } else if (type == 0x24 && len >= 4 && n > 0) {               /* CDC class-specific */
            un_if_t *f = &t[n - 1];
            if (cfg[off + 2] == 0x0F && len >= 13) f->imac = cfg[off + 3];             /* Ethernet Networking */
            else if (cfg[off + 2] == 0x06 && len >= 5) f->union_slave = cfg[off + 4];  /* Union */
        }
        off += len;
    }
    /* control interface: alt 0 only */
    for (int i = 0; i < n; i++) {
        un_if_t *c = &t[i];
        if (c->alt != 0) continue;
        int rndis = (c->cls == 0xE0 && c->sub == 1 && c->proto == 3) || (c->cls == 2 && c->sub == 2 && c->proto == 0xFF);
        int ecm = (c->cls == 2 && c->sub == 6);
        int ncm = (c->cls == 2 && c->sub == 0x0D);
        if (!rndis && !ecm && !ncm) continue;
        if (ncm) { o->kind = UN_KIND_NCM; continue; }
        uint8_t want = c->union_slave ? c->union_slave : (uint8_t)(c->num + 1);
        int best = -1;
        for (int k = 0; k < n; k++) {
            un_if_t *d = &t[k];
            if (d->num != want || d->cls != 0x0A || !d->in_ep || !d->out_ep) continue;
            if (best < 0 || d->alt > t[best].alt) best = k;     /* ECM: the alternate setting that has the endpoints */
        }
        if (best < 0) continue;
        un_if_t *d = &t[best];
        o->kind = rndis ? UN_KIND_RNDIS : UN_KIND_ECM;
        o->ctrl_if = c->num; o->data_if = d->num; o->data_alt = d->alt; o->imac = c->imac;
        o->in_ep = d->in_ep; o->in_mps = d->in_mps; o->in_burst = d->in_burst;
        o->out_ep = d->out_ep; o->out_mps = d->out_mps; o->out_burst = d->out_burst;
        return o->kind;
    }
    return o->kind == UN_KIND_NCM ? UN_KIND_NCM : UN_KIND_NONE;
}

/* ECM: the MAC address is a UTF-16 string of 12 hex digits */
static inline int un_parse_mac_string(const uint8_t *d, uint32_t n, uint8_t mac[6]) {
    if (n < 26 || d[1] != 3) return 0;
    for (int i = 0; i < 6; i++) {
        int v = 0;
        for (int k = 0; k < 2; k++) {
            uint8_t c = d[2 + (i * 2 + k) * 2];
            int h = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (h < 0) return 0;
            v = v * 16 + h;
        }
        mac[i] = (uint8_t)v;
    }
    return 1;
}
#endif
