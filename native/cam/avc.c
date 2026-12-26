/* H.264 по кусочкам. Порядок полей в заголовке взят из стандарта ITU-T H.264, 7.3.2.1.1 и E.1.1. */
#include "avc.h"

#include <string.h>

int avc_next(const uint8_t **at, const uint8_t *end, Nal *nal) {
    const uint8_t *p = *at, *start;
    while (p + 3 <= end && (p[0] || p[1] || p[2] != 1)) p++;
    if (p + 3 > end) return 0;
    start = p += 3;
    while (p + 3 <= end && (p[0] || p[1] || p[2] > 1)) p++;
    if (p + 3 > end) p = end;
    *at = p;
    while (p > start && !p[-1]) p--; /* нули между кусками ничьи */
    nal->data = start;
    nal->size = (uint32_t)(p - start);
    return nal->size > 0 || avc_next(at, end, nal);
}

/* --- биты ------------------------------------------------------------------------------------------ */

typedef struct {
    const uint8_t *data;
    uint32_t bits, at;
    int bad;
} Reader;

typedef struct {
    uint8_t *data;
    uint32_t room, at;
    int bad;
} Writer;

static uint32_t get(Reader *r, int count) {
    uint32_t value = 0;
    while (count--) {
        if (r->at >= r->bits) {
            r->bad = 1;
            return 0;
        }
        value = value << 1 | (r->data[r->at >> 3] >> (7 - (r->at & 7)) & 1);
        r->at++;
    }
    return value;
}

static uint32_t golomb(Reader *r) {
    int zeros = 0;
    while (!get(r, 1)) {
        if (r->bad || ++zeros > 31) {
            r->bad = 1;
            return 0;
        }
    }
    return (1u << zeros) - 1 + get(r, zeros);
}

static void put(Writer *w, uint32_t value, int count) {
    while (count--) {
        if (w->at >> 3 >= w->room) {
            w->bad = 1;
            return;
        }
        if (!(w->at & 7)) w->data[w->at >> 3] = 0;
        w->data[w->at >> 3] |= (value >> count & 1) << (7 - (w->at & 7));
        w->at++;
    }
}

static void copy(Reader *r, Writer *w, uint32_t until) {
    while (r->at < until && !r->bad && !w->bad) put(w, get(r, 1), 1);
}

static void skip_scaling(Reader *r, int size) {
    int last = 8, next = 8, i;
    for (i = 0; i < size && !r->bad; i++) {
        if (next) {
            uint32_t code = golomb(r);
            int change = code & 1 ? (int)(code / 2 + 1) : -(int)(code / 2);
            next = (last + change) & 255;
        }
        if (next) last = next;
    }
}

/* Доходит до места, где заголовок говорит, есть ли в нём описание картинки (VUI). */
static void skip_to_vui(Reader *r) {
    uint32_t profile = get(r, 8), kind, i, count;
    get(r, 16);
    golomb(r);
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 ||
        profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
        kind = golomb(r);
        if (kind == 3) get(r, 1);
        golomb(r);
        golomb(r);
        get(r, 1);
        if (get(r, 1)) {
            for (i = 0; i < (kind == 3 ? 12u : 8u); i++) {
                if (get(r, 1)) skip_scaling(r, i < 6 ? 16 : 64);
            }
        }
    }
    golomb(r);
    kind = golomb(r);
    if (kind == 0) {
        golomb(r);
    } else if (kind == 1) {
        get(r, 1);
        golomb(r);
        golomb(r);
        count = golomb(r);
        for (i = 0; i < count && !r->bad; i++) golomb(r);
    }
    golomb(r);
    get(r, 1);
    golomb(r);
    golomb(r);
    if (!get(r, 1)) get(r, 1);
    get(r, 1);
    if (get(r, 1)) {
        for (i = 0; i < 4; i++) golomb(r);
    }
}

int avc_paint(const uint8_t *sps, uint32_t size, uint8_t *out, uint32_t room) {
    uint8_t plain[256], ready[320];
    uint32_t used = 0, i, zeros, end;
    Reader r = {plain, 0, 0, 0};
    Writer w = {ready, sizeof ready, 0, 0};
    if (size < 5 || size > sizeof plain) return 0;
    for (i = 1, zeros = 0; i < size; i++) { /* первый байт: вид куска. После двух нулей может стоять вставная тройка */
        if (zeros >= 2 && sps[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = sps[i] ? 0 : zeros + 1;
        plain[used++] = sps[i];
    }
    while (used && !plain[used - 1]) used--;
    if (!used) return 0;
    for (end = used * 8 - 1; !(plain[end >> 3] >> (7 - (end & 7)) & 1); end--) {} /* последняя единица закрывает заголовок */
    r.bits = end;
    skip_to_vui(&r);
    if (r.bad) return 0;
    end = r.at;
    r.at = 0;
    copy(&r, &w, end);
    if (get(&r, 1)) {
        put(&w, 1, 1);
        end = r.at;
        if (get(&r, 1) && get(&r, 8) == 255) get(&r, 32); /* форма точек */
        if (get(&r, 1)) get(&r, 1);
        if (r.bad) return 0;
        i = r.at;
        r.at = end;
        copy(&r, &w, i);
        if (get(&r, 1)) { /* прежняя подпись цвета больше не нужна */
            get(&r, 4);
            if (get(&r, 1)) get(&r, 24);
        }
        put(&w, 1, 1);
        put(&w, 5 << 2 | 1, 5);
        put(&w, 0x010101, 24);
        copy(&r, &w, r.bits);
    } else {
        put(&w, 1, 1);
        put(&w, 0, 2);
        put(&w, 1, 1);
        put(&w, 5 << 2 | 1, 5);
        put(&w, 0x010101, 24);
        put(&w, 0, 6); /* остального описания нет */
    }
    put(&w, 1, 1);
    while (w.at & 7) put(&w, 0, 1);
    if (r.bad || w.bad || !room) return 0;
    used = 0;
    out[used++] = sps[0];
    for (i = 0, zeros = 0; i < w.at >> 3; i++) {
        if (used + 2 > room) return 0;
        if (zeros >= 2 && ready[i] <= 3) {
            out[used++] = 3;
            zeros = 0;
        }
        zeros = ready[i] ? 0 : zeros + 1;
        out[used++] = ready[i];
    }
    return (int)used;
}

int avc_head(const Nal *sps, const Nal *pps, uint8_t *out, uint32_t room) {
    uint32_t at = 0;
    int high;
    if (sps->size < 4 || !pps->size || sps->size > 0xFFFF || pps->size > 0xFFFF || room < sps->size + pps->size + 16) return 0;
    out[at++] = 1;
    out[at++] = sps->data[1];
    out[at++] = sps->data[2];
    out[at++] = sps->data[3];
    out[at++] = 0xFF; /* длина каждого куска занимает 4 байта */
    out[at++] = 0xE1;
    out[at++] = (uint8_t)(sps->size >> 8);
    out[at++] = (uint8_t)sps->size;
    memcpy(out + at, sps->data, sps->size);
    at += sps->size;
    out[at++] = 1;
    out[at++] = (uint8_t)(pps->size >> 8);
    out[at++] = (uint8_t)pps->size;
    memcpy(out + at, pps->data, pps->size);
    at += pps->size;
    high = sps->data[1] == 100 || sps->data[1] == 110 || sps->data[1] == 122 || sps->data[1] == 144;
    if (high) { /* цвет 4:2:0, по 8 бит */
        out[at++] = 0xFD;
        out[at++] = 0xF8;
        out[at++] = 0xF8;
        out[at++] = 0;
    }
    return (int)at;
}
