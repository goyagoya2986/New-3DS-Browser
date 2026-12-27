#include "demux_mp4.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FOURCC(a, b, c, d) (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(c) << 8) | (u32)(d))

typedef struct { const u8 *p, *end; } Rd;

static inline size_t rd_left(const Rd *r) { return (size_t)(r->end - r->p); }
static inline u16 be16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static inline u32 be32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }
static inline u64 be64(const u8 *p) { return ((u64)be32(p) << 32) | be32(p + 4); }

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) snprintf(err, n, "%s", msg);
}

/* 次のボックスを取り出す。壊れていたら false */
static bool box_next(Rd *r, u32 *type, Rd *body) {
    if (rd_left(r) < 8) return false;
    u64 size = be32(r->p);
    u32 t = be32(r->p + 4);
    size_t hdr = 8;
    if (size == 1) {
        if (rd_left(r) < 16) return false;
        size = be64(r->p + 8);
        hdr = 16;
    } else if (size == 0) {
        size = rd_left(r);
    }
    if (size < hdr || size > (u64)rd_left(r)) return false;
    body->p = r->p + hdr;
    body->end = r->p + size;
    r->p += size;
    *type = t;
    return true;
}

static bool find_box(Rd parent, u32 want, Rd *out) {
    u32 t;
    Rd b;
    while (box_next(&parent, &t, &b)) {
        if (t == want) { *out = b; return true; }
    }
    return false;
}

void mp4_free(Mp4 *m) {
    free(m->off); free(m->size); free(m->dts); free(m->sync);
    free(m->a_off); free(m->a_size); free(m->a_dts);
    for (int i = 0; i < m->ps_count; i++) free(m->ps[i]);
    memset(m, 0, sizeof *m);
}

u32 mp4_ms(const Mp4 *m, u32 i) {
    if (!m->timescale || i >= m->nsamples) return 0;
    return (u32)(((u64)m->dts[i] * 1000u) / m->timescale);
}

u32 mp4_sample_at_ms(const Mp4 *m, u32 ms) {
    if (m->nsamples == 0) return 0;
    u64 target = ((u64)ms * m->timescale) / 1000u;
    u32 lo = 0, hi = m->nsamples - 1;       /* dts <= target の最後 */
    if (m->dts[0] > target) return 0;
    while (lo < hi) {
        u32 mid = lo + (hi - lo + 1) / 2;
        if (m->dts[mid] <= target) lo = mid; else hi = mid - 1;
    }
    return lo;
}

u32 mp4_prev_sync(const Mp4 *m, u32 i) {
    if (i >= m->nsamples) i = m->nsamples ? m->nsamples - 1 : 0;
    while (i > 0 && !mp4_is_sync(m, i)) i--;
    return i;
}

/* ---- 各テーブルの解析 ---- */

static bool parse_avcc(Mp4 *m, Rd b, char *err, size_t en) {
    if (rd_left(&b) < 7 || b.p[0] != 1) { set_err(err, en, "avcC が不正"); return false; }
    u32 ls = (b.p[4] & 3u) + 1u;
    if (ls == 3) { set_err(err, en, "NAL長フィールド3バイトは非対応"); return false; }
    m->nal_len = (u8)ls;
    const u8 *p = b.p + 5;
    for (int pass = 0; pass < 2; pass++) {          /* 0: SPS, 1: PPS */
        if (p >= b.end) { set_err(err, en, "avcC が途中で終わっている"); return false; }
        u32 cnt = pass == 0 ? (*p++ & 0x1Fu) : *p++;
        for (u32 i = 0; i < cnt; i++) {
            if (b.end - p < 2) { set_err(err, en, "avcC: 長さ欠落"); return false; }
            u32 len = be16(p); p += 2;
            if (len == 0 || (size_t)(b.end - p) < len) { set_err(err, en, "avcC: NAL切れ"); return false; }
            if (m->ps_count >= MP4_MAX_PS) { set_err(err, en, "SPS/PPSが多すぎる"); return false; }
            u8 *copy = (u8 *)malloc(len);
            if (!copy) { set_err(err, en, "メモリ不足"); return false; }
            memcpy(copy, p, len);
            m->ps[m->ps_count] = copy;
            m->ps_len[m->ps_count] = (u16)len;
            m->ps_count++;
            p += len;
        }
    }
    if (m->ps_count < 2) { set_err(err, en, "SPS/PPS が無い"); return false; }
    return true;
}

static bool parse_stsd(Mp4 *m, Rd b, char *err, size_t en) {
    if (rd_left(&b) < 8) { set_err(err, en, "stsd が短い"); return false; }
    Rd ent = { b.p + 8, b.end };
    u32 type;
    Rd body;
    if (!box_next(&ent, &type, &body)) { set_err(err, en, "stsd エントリ不正"); return false; }
    if (type != FOURCC('a', 'v', 'c', '1')) { set_err(err, en, "映像がH.264(avc1)ではない"); return false; }
    if (rd_left(&body) < 78) { set_err(err, en, "avc1 が短い"); return false; }
    m->width = be16(body.p + 24);
    m->height = be16(body.p + 26);
    Rd kids = { body.p + 78, body.end }, avcc;
    if (!find_box(kids, FOURCC('a', 'v', 'c', 'C'), &avcc)) { set_err(err, en, "avcC が無い"); return false; }
    return parse_avcc(m, avcc, err, en);
}

typedef struct {
    Rd stsd, stts, stss, stsc, stsz, stco, co64, ctts;
    bool has_stss, has_stco, has_co64, has_ctts;
} Tables;

static bool parse_trak_tables(Rd trak, Mp4 *m, Tables *t, int *kind, char *err, size_t en) {
    Rd mdia, hdlr, mdhd, minf, stbl;
    *kind = 0;
    if (!find_box(trak, FOURCC('m', 'd', 'i', 'a'), &mdia)) return true;     /* 映像でないtrakは無視 */
    if (!find_box(mdia, FOURCC('h', 'd', 'l', 'r'), &hdlr) || rd_left(&hdlr) < 12) return true;
    u32 handler = be32(hdlr.p + 8);
    if (handler != FOURCC('v', 'i', 'd', 'e') && handler != FOURCC('s', 'o', 'u', 'n')) return true;
    if (!find_box(mdia, FOURCC('m', 'd', 'h', 'd'), &mdhd) || rd_left(&mdhd) < 20) { set_err(err, en, "mdhd が無い"); return false; }
    u32 ver = mdhd.p[0];
    u64 dur;
    if (ver == 1) {
        if (rd_left(&mdhd) < 32) { set_err(err, en, "mdhd が短い"); return false; }
        m->timescale = be32(mdhd.p + 20);
        dur = be64(mdhd.p + 24);
    } else {
        m->timescale = be32(mdhd.p + 12);
        dur = be32(mdhd.p + 16);
    }
    if (m->timescale == 0) { set_err(err, en, "timescale=0"); return false; }
    m->duration_ms = (u32)((dur * 1000u) / m->timescale);

    if (!find_box(mdia, FOURCC('m', 'i', 'n', 'f'), &minf) || !find_box(minf, FOURCC('s', 't', 'b', 'l'), &stbl)) {
        set_err(err, en, "stbl が無い");
        return false;
    }
    memset(t, 0, sizeof *t);
    if (!find_box(stbl, FOURCC('s', 't', 's', 'd'), &t->stsd) || !find_box(stbl, FOURCC('s', 't', 't', 's'), &t->stts) ||
        !find_box(stbl, FOURCC('s', 't', 's', 'c'), &t->stsc) || !find_box(stbl, FOURCC('s', 't', 's', 'z'), &t->stsz)) {
        set_err(err, en, "サンプル表(stsd/stts/stsc/stsz)が無い");
        return false;
    }
    t->has_stss = find_box(stbl, FOURCC('s', 't', 's', 's'), &t->stss);
    t->has_stco = find_box(stbl, FOURCC('s', 't', 'c', 'o'), &t->stco);
    t->has_co64 = find_box(stbl, FOURCC('c', 'o', '6', '4'), &t->co64);
    t->has_ctts = find_box(stbl, FOURCC('c', 't', 't', 's'), &t->ctts);
    if (!t->has_stco && !t->has_co64) { set_err(err, en, "チャンクオフセット表が無い"); return false; }
    *kind = handler == FOURCC('v', 'i', 'd', 'e') ? 1 : 2;
    return true;
}

static bool build_tables(Mp4 *m, const Tables *t, char *err, size_t en) {
    /* stsz */
    Rd z = t->stsz;
    if (rd_left(&z) < 12) { set_err(err, en, "stsz が短い"); return false; }
    u32 fixed = be32(z.p + 4), n = be32(z.p + 8);
    if (n == 0 || n > MP4_MAX_SAMPLES) { set_err(err, en, "サンプル数が範囲外"); return false; }
    if (fixed == 0 && rd_left(&z) - 12 < (size_t)n * 4) { set_err(err, en, "stsz 切れ"); return false; }
    m->nsamples = n;
    m->off = (u32 *)calloc(n, 4);
    m->size = (u32 *)calloc(n, 4);
    m->dts = (u32 *)calloc(n, 4);
    m->sync = (u8 *)calloc((n + 7) / 8, 1);
    if (!m->off || !m->size || !m->dts || !m->sync) { set_err(err, en, "メモリ不足"); return false; }
    for (u32 i = 0; i < n; i++) {
        u32 s = fixed ? fixed : be32(z.p + 12 + (size_t)i * 4);
        if (s > (16u << 20)) { set_err(err, en, "サンプルが大きすぎる"); return false; }
        m->size[i] = s;
        if (s > m->max_sample) m->max_sample = s;
    }

    /* stts → dts */
    Rd s = t->stts;
    if (rd_left(&s) < 8) { set_err(err, en, "stts が短い"); return false; }
    u32 ne = be32(s.p + 4);
    if (ne > (rd_left(&s) - 8) / 8) { set_err(err, en, "stts 切れ"); return false; }
    u64 acc = 0;
    u32 idx = 0;
    for (u32 e = 0; e < ne; e++) {
        u32 cnt = be32(s.p + 8 + (size_t)e * 8), delta = be32(s.p + 12 + (size_t)e * 8);
        for (u32 k = 0; k < cnt; k++) {
            if (idx >= n) { set_err(err, en, "stts のサンプル数が多い"); return false; }
            if (acc > 0xFFFFFFFFull) { set_err(err, en, "時刻がu32を超えた"); return false; }
            m->dts[idx++] = (u32)acc;
            acc += delta;
        }
    }
    if (idx != n) { set_err(err, en, "stts と stsz のサンプル数が不一致"); return false; }

    /* stss → sync */
    if (t->has_stss) {
        Rd ss = t->stss;
        if (rd_left(&ss) < 8) { set_err(err, en, "stss が短い"); return false; }
        u32 cnt = be32(ss.p + 4);
        if (cnt > (rd_left(&ss) - 8) / 4) { set_err(err, en, "stss 切れ"); return false; }
        for (u32 i = 0; i < cnt; i++) {
            u32 v = be32(ss.p + 8 + (size_t)i * 4);
            if (v >= 1 && v <= n) m->sync[(v - 1) >> 3] |= (u8)(1u << ((v - 1) & 7));
        }
    } else {
        memset(m->sync, 0xFF, (n + 7) / 8);
    }
    if (!mp4_is_sync(m, 0)) { set_err(err, en, "先頭サンプルがキーフレームでない"); return false; }

    /* stsc + stco/co64 → off */
    Rd c = t->stsc;
    if (rd_left(&c) < 8) { set_err(err, en, "stsc が短い"); return false; }
    u32 nc = be32(c.p + 4);
    if (nc == 0 || nc > (rd_left(&c) - 8) / 12) { set_err(err, en, "stsc 切れ"); return false; }
    bool wide = !t->has_stco;
    Rd o = wide ? t->co64 : t->stco;
    if (rd_left(&o) < 8) { set_err(err, en, "stco が短い"); return false; }
    u32 nchunks = be32(o.p + 4);
    if (nchunks == 0 || nchunks > (rd_left(&o) - 8) / (wide ? 8 : 4)) { set_err(err, en, "stco 切れ"); return false; }

    u32 si = 0;
    for (u32 e = 0; e < nc; e++) {
        const u8 *ent = c.p + 8 + (size_t)e * 12;
        u32 first = be32(ent), spc = be32(ent + 4);
        u32 next = (e + 1 < nc) ? be32(ent + 12) : nchunks + 1;
        if (first < 1 || next < first || next > nchunks + 1) { set_err(err, en, "stsc が不正"); return false; }
        for (u32 ch = first; ch < next; ch++) {
            u64 pos = wide ? be64(o.p + 8 + (size_t)(ch - 1) * 8) : be32(o.p + 8 + (size_t)(ch - 1) * 4);
            for (u32 k = 0; k < spc; k++) {
                if (si >= n) { set_err(err, en, "チャンク表のサンプル数が多い"); return false; }
                if (pos > 0xFFFFFFFFull) { set_err(err, en, "4GB超のファイルは非対応"); return false; }
                m->off[si] = (u32)pos;
                pos += m->size[si];
                si++;
            }
        }
    }
    if (si != n) { set_err(err, en, "チャンク表とサンプル数が不一致"); return false; }

    /* ctts: 値が一定でなければ並べ替え(Bフレーム)ありとみなす */
    if (t->has_ctts && rd_left(&t->ctts) >= 8) {
        Rd x = t->ctts;
        u32 cn = be32(x.p + 4);
        if (cn > (rd_left(&x) - 8) / 8) { set_err(err, en, "ctts 切れ"); return false; }
        for (u32 i = 1; i < cn; i++) {
            if (be32(x.p + 8 + (size_t)i * 8 + 4) != be32(x.p + 8 + 4)) { m->has_bframes = true; break; }
        }
    }
    return true;
}

/* esds の記述子長(可変長) */
static size_t desc_len(const u8 **p, const u8 *end) {
    size_t v = 0;
    for (int i = 0; i < 4 && *p < end; i++) {
        u8 c = *(*p)++;
        v = (v << 7) | (c & 0x7F);
        if (!(c & 0x80)) break;
    }
    return v;
}

/* stsd の mp4a から AudioSpecificConfig を取り出す */
static bool parse_mp4a(Mp4 *m, Rd b) {
    if (rd_left(&b) < 8) return false;
    Rd ent = { b.p + 8, b.end };
    u32 type;
    Rd body;
    if (!box_next(&ent, &type, &body) || type != FOURCC('m', 'p', '4', 'a') || rd_left(&body) < 28) return false;
    size_t skip = be16(body.p + 8) == 1 ? 44 : 28;
    if (rd_left(&body) < skip) return false;
    Rd inner = { body.p + skip, body.end }, es;
    if (!find_box(inner, FOURCC('e', 's', 'd', 's'), &es) || rd_left(&es) < 6) return false;
    const u8 *p = es.p + 4, *end = es.end;
    if (*p++ != 0x03) return false;
    desc_len(&p, end);
    if (end - p < 3) return false;
    u8 flags = p[2];
    p += 3;
    if (flags & 0x80) p += 2;
    if (flags & 0x40) { if (p >= end) return false; p += 1 + *p; }
    if (flags & 0x20) p += 2;
    if (p >= end || *p++ != 0x04) return false;
    desc_len(&p, end);
    if (end - p < 13) return false;
    p += 13;
    if (p >= end || *p++ != 0x05) return false;
    size_t n = desc_len(&p, end);
    if (n < 2 || n > sizeof m->asc || n > (size_t)(end - p)) return false;
    memcpy(m->asc, p, n);
    m->asc_len = (u8)n;
    return true;
}

bool mp4_parse_moov(Mp4 *m, const u8 *data, size_t len, char *err, size_t en) {
    memset(m, 0, sizeof *m);
    Rd moov = { data, data + len }, body;
    u32 type;
    bool found = false;
    while (box_next(&moov, &type, &body)) {
        if (type != FOURCC('t', 'r', 'a', 'k')) continue;
        Tables t;
        Mp4 tr;
        memset(&tr, 0, sizeof tr);
        int kind;
        if (!parse_trak_tables(body, &tr, &t, &kind, err, en)) { mp4_free(m); return false; }
        if (kind == 1 && !found) {
            m->timescale = tr.timescale;
            m->duration_ms = tr.duration_ms;
            if (!parse_stsd(m, t.stsd, err, en) || !build_tables(m, &t, err, en)) { mp4_free(m); return false; }
            found = true;
        } else if (kind == 2 && !m->a_n && parse_mp4a(m, t.stsd)) {
            char ignore[64];                      /* 音声が壊れていても映像は再生する */
            if (build_tables(&tr, &t, ignore, sizeof ignore)) {
                m->a_n = tr.nsamples;
                m->a_timescale = tr.timescale;
                m->a_max = tr.max_sample;
                m->a_off = tr.off; m->a_size = tr.size; m->a_dts = tr.dts;
                free(tr.sync);
            } else {
                mp4_free(&tr);
            }
        }
    }
    if (!found) { set_err(err, en, "映像トラックが見つからない"); mp4_free(m); return false; }
    if (m->width == 0 || m->height == 0) { set_err(err, en, "解像度が0"); mp4_free(m); return false; }
    return true;
}

bool mp4_open(Mp4 *m, HttpStream *hs, const volatile u32 *cancel, char *err, size_t en) {
    memset(m, 0, sizeof *m);
    hs_seek(hs, 0);
    u64 pos = 0;
    for (int guard = 0; guard < 64; guard++) {
        u8 h[16];
        if (hs_read_full(hs, h, 8, 30000, cancel) != HS_READ_OK) { set_err(err, en, "MP4ヘッダの受信に失敗"); return false; }
        u64 size = be32(h);
        u32 type = be32(h + 4);
        u64 hdr = 8;
        if (size == 1) {
            if (hs_read_full(hs, h + 8, 8, 30000, cancel) != HS_READ_OK) { set_err(err, en, "MP4ヘッダの受信に失敗"); return false; }
            size = be64(h + 8);
            hdr = 16;
        } else if (size == 0) {
            u64 total;
            if (!hs_total_size(hs, &total) || total < pos) { set_err(err, en, "サイズ不明のボックス"); return false; }
            size = total - pos;
        }
        if (size < hdr) { set_err(err, en, "ボックスサイズが不正"); return false; }

        if (type == FOURCC('m', 'o', 'o', 'v')) {
            u64 body = size - hdr;
            if (body == 0 || body > MP4_MAX_MOOV) { set_err(err, en, "moov が大きすぎる/空"); return false; }
            u8 *buf = (u8 *)malloc((size_t)body);
            if (!buf) { set_err(err, en, "メモリ不足"); return false; }
            if (hs_read_full(hs, buf, (size_t)body, 30000, cancel) != HS_READ_OK) {
                free(buf);
                set_err(err, en, "moov の受信に失敗");
                return false;
            }
            bool ok = mp4_parse_moov(m, buf, (size_t)body, err, en);
            free(buf);
            return ok;
        }
        pos += size;
        u64 total;
        if (hs_total_size(hs, &total) && pos >= total) break;
        hs_seek(hs, pos);              /* mdat などは読み飛ばす(遠ければ Range で張り直す) */
    }
    set_err(err, en, "moov が見つからない");
    return false;
}
