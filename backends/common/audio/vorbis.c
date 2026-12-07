/*
 * audio.decode – Ogg Vorbis (Vorbis I).
 *
 * Ogg: Seiten des ersten logischen Stroms, Pakete über Seitengrenzen hinweg.
 * Vorbis: Identifikations- und Setup-Kopf (Codebooks mit Huffman-Baum und
 * Vektorquantisierung Typ 1/2, Floor 1, Residuen 0/1/2, Mappings mit
 * Kanalkopplung, Modi), Audiopakete mit Floor-Kurve, Residuen, Entkopplung,
 * IMDCT (über eine komplexe FFT der Länge n/4), Vorbis-Fenster und
 * Überlappung. Die Länge kommt aus der Granule-Position der letzten Seite;
 * das Ende wird darauf gekürzt.
 *
 * Nicht unterstützt (NHAL_ERR_UNSUPPORTED): Floor 0 (LSP, von heutigen
 * Encodern nicht mehr benutzt), mehr als 8 Kanäle. Kein libm.
 */
#include "codecs.h"

#include <string.h>

#define V_PI 3.14159265358979323846
#define MAX_CH 8

/* ── Mathematik ohne libm ─────────────────────────────────────────────── */

static double v_cos(double x) {
    const double two_pi = 2.0 * V_PI;
    x -= two_pi * (double)(long long)(x / two_pi);
    if (x > V_PI) x -= two_pi;
    if (x < -V_PI) x += two_pi;
    const double x2 = x * x;
    double term = 1.0, sum = 1.0;
    for (int n = 1; n < 22; ++n) {
        term *= -x2 / (double)((2 * n - 1) * (2 * n));
        sum += term;
    }
    return sum;
}
static double v_sin(double x) { return v_cos(x - V_PI / 2.0); }
static double v_exp(double x) { /* e^x über Halbieren und Reihe */
    int halvings = 0;
    while (x > 0.5 || x < -0.5) {
        x *= 0.5;
        ++halvings;
    }
    double term = 1.0, sum = 1.0;
    for (int n = 1; n < 20; ++n) {
        term *= x / n;
        sum += term;
    }
    while (halvings--) sum *= sum;
    return sum;
}
static double v_ldexp(double v, int e) {
    while (e > 0) {
        v *= 2.0;
        --e;
    }
    while (e < 0) {
        v *= 0.5;
        ++e;
    }
    return v;
}
static int ilog(uint32_t v) {
    int n = 0;
    while (v) {
        ++n;
        v >>= 1;
    }
    return n;
}

/* ── Bitleser (LSB zuerst, wie Vorbis) ────────────────────────────────── */

typedef struct vbits {
    const uint8_t* p;
    size_t size, pos;
    bool over;
} vbits;

static uint32_t vb_read(vbits* b, int n) { /* n ≤ 32 */
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) {
        const size_t byte = b->pos >> 3;
        uint32_t bit = 0;
        if (byte < b->size) bit = (b->p[byte] >> (b->pos & 7u)) & 1u;
        else b->over = true;
        v |= bit << i;
        ++b->pos;
    }
    return v;
}

/* ── Speicher: Arena in Blöcken ───────────────────────────────────────── */

typedef struct arena_block {
    struct arena_block* next;
    size_t size, used;
} arena_block;

typedef struct arena {
    const nhal_allocator* a;
    arena_block* head;
    size_t total;
} arena;

#define ARENA_LIMIT (48u * 1024u * 1024u)

static void* arena_alloc(arena* ar, size_t bytes) {
    bytes = (bytes + 15u) & ~(size_t)15u;
    if (bytes > ARENA_LIMIT) return NULL;
    if (!ar->head || ar->head->size - ar->head->used < bytes) {
        size_t size = bytes + sizeof(arena_block) + 16u;
        if (size < 256u * 1024u) size = 256u * 1024u;
        if (ar->total + size > ARENA_LIMIT) return NULL;
        arena_block* blk = (arena_block*)ar->a->alloc(ar->a->user, size, 16u);
        if (!blk) return NULL;
        blk->next = ar->head;
        blk->size = size;
        blk->used = (sizeof(arena_block) + 15u) & ~(size_t)15u;
        ar->head = blk;
        ar->total += size;
    }
    void* p = (uint8_t*)ar->head + ar->head->used;
    ar->head->used += bytes;
    memset(p, 0, bytes);
    return p;
}

static void arena_free(arena* ar) {
    while (ar->head) {
        arena_block* n = ar->head->next;
        ar->a->free(ar->a->user, ar->head, ar->head->size);
        ar->head = n;
    }
}

/* ── Ogg ──────────────────────────────────────────────────────────────── */

typedef struct ogg_reader {
    const uint8_t* p;
    size_t n, page;      /* Anfang der aktuellen Seite */
    uint32_t serial;
    int seg, nseg;       /* nächstes Segment */
    size_t body;         /* Lesestelle im Seitenkörper */
    bool started;
} ogg_reader;

static bool page_at(const uint8_t* p, size_t n, size_t at, int* nseg, size_t* body, size_t* end) {
    if (at + 27 > n || memcmp(p + at, "OggS", 4) || p[at + 4] != 0) return false;
    const int ns = p[at + 26];
    if (at + 27 + (size_t)ns > n) return false;
    size_t len = 0;
    for (int i = 0; i < ns; ++i) len += p[at + 27 + (size_t)i];
    *nseg = ns;
    *body = at + 27 + (size_t)ns;
    *end = *body + len;
    return *end <= n;
}

static uint32_t rd32le(const uint8_t* q) { return (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | (uint32_t)q[3] << 24; }

/* Nächste Seite des Stroms ab at; false am Ende. */
static bool next_page(ogg_reader* r, size_t at) {
    for (; at + 27 <= r->n; ++at) {
        int ns;
        size_t body, end;
        if (!page_at(r->p, r->n, at, &ns, &body, &end)) continue;
        const uint32_t serial = rd32le(r->p + at + 14);
        if (!r->started) {
            r->serial = serial;
            r->started = true;
        } else if (serial != r->serial) {
            at = end - 1;
            continue;
        }
        r->page = at;
        r->nseg = ns;
        r->seg = 0;
        r->body = body;
        return true;
    }
    return false;
}

/* Nächstes Paket in buf (wächst über die Arena nicht: eigener Puffer). */
typedef struct packet_buf {
    const nhal_allocator* a;
    uint8_t* data;
    size_t len, cap;
} packet_buf;

static bool pb_append(packet_buf* pb, const uint8_t* src, size_t n) {
    if (pb->len + n > pb->cap) {
        size_t cap = pb->cap ? pb->cap * 2 : 65536;
        while (cap < pb->len + n) cap *= 2;
        if (cap > ARENA_LIMIT) return false;
        uint8_t* d = (uint8_t*)pb->a->alloc(pb->a->user, cap, 16u);
        if (!d) return false;
        if (pb->data) {
            memcpy(d, pb->data, pb->len);
            pb->a->free(pb->a->user, pb->data, pb->cap);
        }
        pb->data = d;
        pb->cap = cap;
    }
    memcpy(pb->data + pb->len, src, n);
    pb->len += n;
    return true;
}

/* true = Paket vollständig in pb; granule = Granule der Seite, auf der es endet. */
static bool next_packet(ogg_reader* r, packet_buf* pb, int64_t* granule) {
    pb->len = 0;
    for (;;) {
        if (r->seg >= r->nseg) {
            size_t ns_dummy, end;
            int nseg;
            size_t body;
            (void)ns_dummy;
            if (!r->started) {
                if (!next_page(r, 0)) return false;
            } else {
                if (!page_at(r->p, r->n, r->page, &nseg, &body, &end)) return false;
                if (!next_page(r, end)) return false;
            }
            continue;
        }
        const uint8_t lace = r->p[r->page + 27 + (size_t)r->seg];
        if (!pb_append(pb, r->p + r->body, lace)) return false;
        r->body += lace;
        ++r->seg;
        if (lace < 255) {
            const uint8_t* g = r->p + r->page + 6;
            *granule = (int64_t)((uint64_t)rd32le(g) | (uint64_t)rd32le(g + 4) << 32);
            return true;
        }
    }
}

/* ── Setup ────────────────────────────────────────────────────────────── */

typedef struct codebook {
    int dims, entries;
    int32_t (*tree)[2]; /* > 0 Knoten, < 0 Eintrag (−1 − e), 0 fehlt */
    int nodes;
    bool single;        /* genau ein benutzter Eintrag */
    int single_entry;
    float* vq;          /* entries × dims, NULL ohne Lookup */
} codebook;

typedef struct floor1 {
    int partitions, classes_max;
    uint8_t part_class[32];
    uint8_t dims[16], subclasses[16];
    int16_t masterbook[16], subbook[16][8];
    int multiplier, values;
    uint16_t x[65];
    uint8_t low[65], high[65];
    uint8_t order[65]; /* Indizes nach x sortiert */
} floor1;

typedef struct residue {
    int type;
    uint32_t begin, end, psize;
    int classes, classbook;
    int16_t books[64][8];
} residue;

typedef struct mapping {
    int submaps, couplings;
    uint8_t mag[256], ang[256];
    uint8_t mux[MAX_CH];
    uint8_t floor[16], residue[16];
} mapping;

typedef struct vmode {
    int blockflag, mapping;
} vmode;

typedef struct vorbis {
    arena ar;
    int channels, rate;
    int bs[2];
    int ncodebooks, nfloors, nresidues, nmappings, nmodes;
    codebook* books;
    floor1* floors;
    residue* residues;
    mapping* maps;
    vmode modes[64];
    float* slope[2];   /* Fensterflanken der Länge bs/2 */
    float* twiddle[2]; /* IMDCT: Vor-/Nachdrehung und FFT */
    float* dbtab;
} vorbis;

static float float32_unpack(uint32_t x) {
    const double mant = (double)(x & 0x1FFFFFu);
    const int exp = (int)((x & 0x7FE00000u) >> 21);
    const double v = v_ldexp(mant, exp - 788);
    return (float)((x & 0x80000000u) ? -v : v);
}

static int lookup1_values(int entries, int dims) {
    int lo = 0, hi = entries > 0 ? entries : 0;
    while (lo < hi) { /* größtes r mit r^dims ≤ entries */
        const int mid = lo + (hi - lo + 1) / 2;
        uint64_t p = 1;
        bool big = false;
        for (int i = 0; i < dims && !big; ++i) {
            p *= (uint64_t)mid;
            if (p > (uint64_t)entries) big = true;
        }
        if (big) hi = mid - 1;
        else lo = mid;
    }
    return lo;
}

/* Huffman-Baum: Eintrag an die erste freie Stelle der Tiefe len (kleinster Code). */
static bool build_codebook_tree(vorbis* v, codebook* cb, const uint8_t* lens) {
    int used = 0, last = -1;
    for (int e = 0; e < cb->entries; ++e)
        if (lens[e]) {
            ++used;
            last = e;
        }
    if (used == 0) return true;
    if (used == 1) {
        cb->single = true;
        cb->single_entry = last;
        return true;
    }
    const int max_nodes = 2 * used + 2;
    cb->tree = (int32_t(*)[2])arena_alloc(&v->ar, sizeof(int32_t[2]) * (size_t)max_nodes);
    uint8_t* minfree = (uint8_t*)arena_alloc(&v->ar, (size_t)max_nodes); /* kleinste freie Tiefe im Teilbaum, 255 = voll */
    if (!cb->tree || !minfree) return false;
    cb->nodes = 2; /* 1 = Wurzel */
    minfree[1] = 1;
    int path[34];
    for (int e = 0; e < cb->entries; ++e) {
        const int len = lens[e];
        if (!len) continue;
        if (minfree[1] > len) return false; /* überbestimmt */
        int n = 1, depth = 0, steps = 0;
        path[steps++] = 1;
        for (;;) {
            int chosen = -1;
            for (int bit = 0; bit < 2 && chosen < 0; ++bit) {
                const int32_t c = cb->tree[n][bit];
                if (c == 0 && depth + 1 <= len) chosen = bit;
                else if (c > 0 && minfree[c] <= len) chosen = bit;
            }
            if (chosen < 0) return false;
            const int32_t c = cb->tree[n][chosen];
            if (depth + 1 == len) {
                cb->tree[n][chosen] = -1 - e;
                break;
            }
            if (c == 0) {
                if (cb->nodes >= max_nodes) return false;
                const int nn = cb->nodes++;
                cb->tree[nn][0] = cb->tree[nn][1] = 0;
                minfree[nn] = (uint8_t)(depth + 2);
                cb->tree[n][chosen] = nn;
                n = nn;
            } else {
                n = c;
            }
            ++depth;
            path[steps++] = n;
        }
        /* freie Tiefen entlang des Pfads neu berechnen */
        for (int s = steps - 1; s >= 0; --s) {
            const int node = path[s];
            int best = 255;
            for (int bit = 0; bit < 2; ++bit) {
                const int32_t c = cb->tree[node][bit];
                const int f = c == 0 ? s + 1 : c > 0 ? minfree[c] : 255;
                if (f < best) best = f;
            }
            minfree[node] = (uint8_t)best;
        }
    }
    return true;
}

static int decode_entry(const codebook* cb, vbits* b) {
    if (cb->single) {
        vb_read(b, 1);
        return cb->single_entry;
    }
    if (!cb->tree) return -1;
    int n = 1;
    for (int i = 0; i < 33; ++i) {
        const int32_t c = cb->tree[n][vb_read(b, 1)];
        if (c < 0) return -1 - c;
        if (c == 0 || b->over) return -1;
        n = c;
    }
    return -1;
}

static nhal_status bad(const char* why) { return nhal_status_error(NHAL_ERR_INVALID_ARGUMENT, why); }

static nhal_status read_codebook(vorbis* v, vbits* b, codebook* cb) {
    if (vb_read(b, 24) != 0x564342u) return bad("Vorbis: Codebook ohne Kennung");
    cb->dims = (int)vb_read(b, 16);
    cb->entries = (int)vb_read(b, 24);
    if (cb->dims < 1 || cb->entries < 1 || cb->entries > (1 << 20)) return bad("Vorbis: Codebook-Größe ungültig");
    uint8_t* lens = (uint8_t*)arena_alloc(&v->ar, (size_t)cb->entries);
    if (!lens) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    if (vb_read(b, 1)) { /* geordnet */
        int e = 0, len = (int)vb_read(b, 5) + 1;
        while (e < cb->entries) {
            const int count = (int)vb_read(b, ilog((uint32_t)(cb->entries - e)));
            if (len > 32 || e + count > cb->entries) return bad("Vorbis: Codebook-Längen ungültig");
            for (int i = 0; i < count; ++i) lens[e++] = (uint8_t)len;
            ++len;
            if (b->over) return bad("Vorbis: Setup abgeschnitten");
        }
    } else {
        const bool sparse = vb_read(b, 1);
        for (int e = 0; e < cb->entries; ++e)
            lens[e] = (!sparse || vb_read(b, 1)) ? (uint8_t)(vb_read(b, 5) + 1) : 0;
    }
    if (b->over) return bad("Vorbis: Setup abgeschnitten");
    if (!build_codebook_tree(v, cb, lens)) return bad("Vorbis: Huffman-Längen ergeben keinen gültigen Baum");
    const uint32_t lookup = vb_read(b, 4);
    if (lookup == 1 || lookup == 2) {
        const float minv = float32_unpack(vb_read(b, 32));
        const float delta = float32_unpack(vb_read(b, 32));
        const int bits = (int)vb_read(b, 4) + 1;
        const bool seq = vb_read(b, 1);
        const int nvals = lookup == 1 ? lookup1_values(cb->entries, cb->dims) : cb->entries * cb->dims;
        if (nvals <= 0 || (uint64_t)cb->entries * (uint64_t)cb->dims > (8u << 20)) return bad("Vorbis: VQ-Tabelle zu groß");
        uint32_t* mult = (uint32_t*)arena_alloc(&v->ar, sizeof(uint32_t) * (size_t)nvals);
        cb->vq = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)cb->entries * (size_t)cb->dims);
        if (!mult || !cb->vq) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
        for (int i = 0; i < nvals; ++i) mult[i] = vb_read(b, bits);
        if (b->over) return bad("Vorbis: Setup abgeschnitten");
        for (int e = 0; e < cb->entries; ++e) {
            float last = 0.0f;
            uint64_t div = 1;
            for (int d = 0; d < cb->dims; ++d) {
                const uint32_t idx = lookup == 1 ? (uint32_t)(((uint64_t)e / div) % (uint64_t)nvals)
                                                 : (uint32_t)(e * cb->dims + d);
                const float val = (float)mult[idx] * delta + minv + last;
                cb->vq[(size_t)e * (size_t)cb->dims + (size_t)d] = val;
                if (seq) last = val;
                div *= (uint64_t)nvals;
            }
        }
    } else if (lookup != 0) {
        return bad("Vorbis: Lookup-Typ ungültig");
    }
    return nhal_status_ok();
}

static nhal_status read_setup(vorbis* v, const uint8_t* pk, size_t len) {
    vbits b = { pk, len, 0, false };
    if (len < 7 || vb_read(&b, 8) != 5 || memcmp(pk + 1, "vorbis", 6)) return bad("Vorbis: Setup-Kopf fehlt");
    b.pos = 7 * 8;
    v->ncodebooks = (int)vb_read(&b, 8) + 1;
    v->books = (codebook*)arena_alloc(&v->ar, sizeof(codebook) * (size_t)v->ncodebooks);
    if (!v->books) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    for (int i = 0; i < v->ncodebooks; ++i) {
        const nhal_status s = read_codebook(v, &b, &v->books[i]);
        if (s.code != NHAL_OK) return s;
    }
    const int times = (int)vb_read(&b, 6) + 1; /* Platzhalter, immer 0 */
    for (int i = 0; i < times; ++i)
        if (vb_read(&b, 16) != 0) return bad("Vorbis: Zeitbereich ungültig");
    /* Floors */
    v->nfloors = (int)vb_read(&b, 6) + 1;
    v->floors = (floor1*)arena_alloc(&v->ar, sizeof(floor1) * (size_t)v->nfloors);
    if (!v->floors) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    for (int i = 0; i < v->nfloors; ++i) {
        const uint32_t type = vb_read(&b, 16);
        if (type == 0) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Vorbis mit Floor 0 (LSP) wird nicht unterstützt");
        if (type != 1) return bad("Vorbis: Floor-Typ ungültig");
        floor1* f = &v->floors[i];
        f->partitions = (int)vb_read(&b, 5);
        int maxc = -1;
        for (int p = 0; p < f->partitions; ++p) {
            f->part_class[p] = (uint8_t)vb_read(&b, 4);
            if (f->part_class[p] > maxc) maxc = f->part_class[p];
        }
        for (int c = 0; c <= maxc; ++c) {
            f->dims[c] = (uint8_t)(vb_read(&b, 3) + 1);
            f->subclasses[c] = (uint8_t)vb_read(&b, 2);
            f->masterbook[c] = f->subclasses[c] ? (int16_t)vb_read(&b, 8) : -1;
            if (f->masterbook[c] >= v->ncodebooks) return bad("Vorbis: Floor-Codebook ungültig");
            for (int k = 0; k < (1 << f->subclasses[c]); ++k) {
                f->subbook[c][k] = (int16_t)((int)vb_read(&b, 8) - 1);
                if (f->subbook[c][k] >= v->ncodebooks) return bad("Vorbis: Floor-Codebook ungültig");
            }
        }
        f->multiplier = (int)vb_read(&b, 2) + 1;
        const int rangebits = (int)vb_read(&b, 4);
        f->x[0] = 0;
        f->x[1] = (uint16_t)(1u << rangebits);
        f->values = 2;
        for (int p = 0; p < f->partitions; ++p)
            for (int d = 0; d < f->dims[f->part_class[p]]; ++d) {
                if (f->values >= 65) return bad("Vorbis: zu viele Floor-Punkte");
                f->x[f->values++] = (uint16_t)vb_read(&b, rangebits);
            }
        /* Nachbarn und Sortierung */
        for (int k = 0; k < f->values; ++k) f->order[k] = (uint8_t)k;
        for (int k = 1; k < f->values; ++k)
            for (int m = k; m > 0 && f->x[f->order[m - 1]] > f->x[f->order[m]]; --m) {
                const uint8_t t = f->order[m];
                f->order[m] = f->order[m - 1];
                f->order[m - 1] = t;
            }
        for (int k = 1; k < f->values; ++k)
            if (f->x[f->order[k]] == f->x[f->order[k - 1]]) return bad("Vorbis: doppelte Floor-Punkte");
        for (int k = 2; k < f->values; ++k) {
            int lo = 0, hi = 1;
            for (int m = 0; m < k; ++m) {
                if (f->x[m] < f->x[k] && f->x[m] > f->x[lo]) lo = m;
                if (f->x[m] > f->x[k] && f->x[m] < f->x[hi]) hi = m;
            }
            f->low[k] = (uint8_t)lo;
            f->high[k] = (uint8_t)hi;
        }
    }
    /* Residuen */
    v->nresidues = (int)vb_read(&b, 6) + 1;
    v->residues = (residue*)arena_alloc(&v->ar, sizeof(residue) * (size_t)v->nresidues);
    if (!v->residues) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    for (int i = 0; i < v->nresidues; ++i) {
        residue* r = &v->residues[i];
        r->type = (int)vb_read(&b, 16);
        if (r->type > 2) return bad("Vorbis: Residue-Typ ungültig");
        r->begin = vb_read(&b, 24);
        r->end = vb_read(&b, 24);
        r->psize = vb_read(&b, 24) + 1;
        r->classes = (int)vb_read(&b, 6) + 1;
        r->classbook = (int)vb_read(&b, 8);
        if (r->classbook >= v->ncodebooks) return bad("Vorbis: Residue-Codebook ungültig");
        uint8_t cascade[64];
        for (int c = 0; c < r->classes; ++c) {
            uint32_t lo = vb_read(&b, 3), hi = 0;
            if (vb_read(&b, 1)) hi = vb_read(&b, 5);
            cascade[c] = (uint8_t)(hi * 8u + lo);
        }
        for (int c = 0; c < r->classes; ++c)
            for (int pass = 0; pass < 8; ++pass) {
                r->books[c][pass] = -1;
                if (cascade[c] & (1u << pass)) {
                    r->books[c][pass] = (int16_t)vb_read(&b, 8);
                    if (r->books[c][pass] >= v->ncodebooks || !v->books[r->books[c][pass]].vq)
                        return bad("Vorbis: Residue-Codebook ohne Werte");
                }
            }
    }
    /* Mappings */
    v->nmappings = (int)vb_read(&b, 6) + 1;
    v->maps = (mapping*)arena_alloc(&v->ar, sizeof(mapping) * (size_t)v->nmappings);
    if (!v->maps) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    for (int i = 0; i < v->nmappings; ++i) {
        mapping* m = &v->maps[i];
        if (vb_read(&b, 16) != 0) return bad("Vorbis: Mapping-Typ ungültig");
        m->submaps = vb_read(&b, 1) ? (int)vb_read(&b, 4) + 1 : 1;
        m->couplings = vb_read(&b, 1) ? (int)vb_read(&b, 8) + 1 : 0;
        const int cb = ilog((uint32_t)(v->channels - 1));
        for (int c = 0; c < m->couplings; ++c) {
            m->mag[c] = (uint8_t)vb_read(&b, cb);
            m->ang[c] = (uint8_t)vb_read(&b, cb);
            if (m->mag[c] == m->ang[c] || m->mag[c] >= v->channels || m->ang[c] >= v->channels)
                return bad("Vorbis: Kopplung ungültig");
        }
        if (vb_read(&b, 2) != 0) return bad("Vorbis: Mapping ungültig");
        for (int c = 0; c < v->channels; ++c) {
            m->mux[c] = m->submaps > 1 ? (uint8_t)vb_read(&b, 4) : 0;
            if (m->mux[c] >= m->submaps) return bad("Vorbis: Mapping ungültig");
        }
        for (int s = 0; s < m->submaps; ++s) {
            vb_read(&b, 8);
            m->floor[s] = (uint8_t)vb_read(&b, 8);
            m->residue[s] = (uint8_t)vb_read(&b, 8);
            if (m->floor[s] >= v->nfloors || m->residue[s] >= v->nresidues) return bad("Vorbis: Mapping ungültig");
        }
    }
    v->nmodes = (int)vb_read(&b, 6) + 1;
    for (int i = 0; i < v->nmodes; ++i) {
        v->modes[i].blockflag = (int)vb_read(&b, 1);
        if (vb_read(&b, 16) || vb_read(&b, 16)) return bad("Vorbis: Modus ungültig");
        v->modes[i].mapping = (int)vb_read(&b, 8);
        if (v->modes[i].mapping >= v->nmappings) return bad("Vorbis: Modus ungültig");
    }
    if (!vb_read(&b, 1) || b.over) return bad("Vorbis: Setup abgeschnitten");
    return nhal_status_ok();
}

/* Fensterflanken und IMDCT-Tabellen für beide Blockgrößen. */
static bool prepare(vorbis* v) {
    v->dbtab = (float*)arena_alloc(&v->ar, sizeof(float) * 256);
    if (!v->dbtab) return false;
    /* floor1_inverse_dB_table: geometrische Reihe von 1,0649863e-07 bis 1 */
    const double ln_min = -16.05502; /* ln(1,0649863e-07) */
    for (int i = 0; i < 256; ++i) v->dbtab[i] = (float)v_exp(ln_min * (255 - i) / 255.0);
    for (int k = 0; k < 2; ++k) {
        const int n = v->bs[k], half = n / 2, quarter = n / 4;
        v->slope[k] = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)half);
        v->twiddle[k] = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)(quarter * 4 + half));
        if (!v->slope[k] || !v->twiddle[k]) return false;
        for (int i = 0; i < half; ++i) {
            const double s = v_sin((i + 0.5) / half * V_PI / 2.0);
            v->slope[k][i] = (float)v_sin(V_PI / 2.0 * s * s);
        }
        /* DCT-IV der Länge M = n/2: Vor-/Nachdrehung je M/2 komplex, FFT-Wurzeln M/2 */
        const int M = half, H = M / 2;
        float* t = v->twiddle[k];
        for (int j = 0; j < H; ++j) {
            const double a = -V_PI * (4.0 * j + 1.0) / (4.0 * M);
            t[2 * j] = (float)v_cos(a);
            t[2 * j + 1] = (float)v_sin(a);
            const double c = -V_PI * j / (double)M;
            t[2 * H + 2 * j] = (float)v_cos(c);
            t[2 * H + 2 * j + 1] = (float)v_sin(c);
            const double w = -2.0 * V_PI * j / (double)H;
            t[4 * H + 2 * j] = (float)v_cos(w);
            t[4 * H + 2 * j + 1] = (float)v_sin(w);
        }
    }
    return true;
}

/* ── Audio ────────────────────────────────────────────────────────────── */

static void fft(float* re, float* im, int n, const float* w /* n komplexe Wurzeln exp(−2πik/n) */) {
    for (int i = 1, j = 0; i < n; ++i) { /* Bitumkehr */
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const int step = n / len;
        for (int i = 0; i < n; i += len)
            for (int k = 0; k < len / 2; ++k) {
                const float wr = w[2 * k * step], wi = w[2 * k * step + 1];
                const int a = i + k, b = i + k + len / 2;
                const float xr = re[b] * wr - im[b] * wi, xi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
    }
}

/* IMDCT: n/2 Koeffizienten → n Samples, y[i] = Σ X[k]·cos(2π/n·(i + ½ + n/4)(k + ½)). */
static void imdct(const vorbis* v, int k, const float* X, float* y, float* work) {
    const int n = v->bs[k], M = n / 2, H = M / 2;
    const float* t = v->twiddle[k];
    float* re = work;
    float* im = work + H;
    float* u = work + 2 * H;
    for (int j = 0; j < H; ++j) {
        const float pr = X[2 * j], pi = X[M - 1 - 2 * j];
        re[j] = pr * t[2 * j] - pi * t[2 * j + 1];
        im[j] = pr * t[2 * j + 1] + pi * t[2 * j];
    }
    fft(re, im, H, t + 4 * H);
    for (int j = 0; j < H; ++j) {
        const float cr = t[2 * H + 2 * j], ci = t[2 * H + 2 * j + 1];
        const float qr = re[j] * cr - im[j] * ci, qi = re[j] * ci + im[j] * cr;
        u[2 * j] = qr;
        u[M - 1 - 2 * j] = -qi;
    }
    for (int i = 0; i < n; ++i) {
        const int m = i + M / 2;
        y[i] = m < M ? u[m] : m < 2 * M ? -u[2 * M - 1 - m] : -u[m - 2 * M];
    }
}

static int render_point(int x0, int y0, int x1, int y1, int x) {
    const int dy = y1 - y0, adx = x1 - x0;
    const int ady = dy < 0 ? -dy : dy;
    const int off = adx ? ady * (x - x0) / adx : 0;
    return dy < 0 ? y0 - off : y0 + off;
}

static void render_line(const vorbis* v, int x0, int y0, int x1, int y1, float* out, int n) {
    const int dy = y1 - y0, adx = x1 - x0;
    if (adx <= 0) return;
    int ady = dy < 0 ? -dy : dy;
    const int base = dy / adx;
    const int sy = dy < 0 ? base - 1 : base + 1;
    ady -= (base < 0 ? -base : base) * adx;
    int y = y0, err = 0;
    if (x0 < n) out[x0] *= v->dbtab[y < 0 ? 0 : y > 255 ? 255 : y];
    for (int x = x0 + 1; x < x1 && x < n; ++x) {
        err += ady;
        if (err >= adx) {
            err -= adx;
            y += sy;
        } else {
            y += base;
        }
        out[x] *= v->dbtab[y < 0 ? 0 : y > 255 ? 255 : y];
    }
}

/* Floor 1 lesen; false = Kanal unbenutzt. y bekommt die Endwerte. */
static bool floor_decode(const vorbis* v, const floor1* f, vbits* b, int* y) {
    if (!vb_read(b, 1)) return false;
    static const int ranges[4] = { 256, 128, 86, 64 };
    const int range = ranges[f->multiplier - 1];
    const int bits = ilog((uint32_t)(range - 1));
    y[0] = (int)vb_read(b, bits);
    y[1] = (int)vb_read(b, bits);
    int off = 2;
    for (int p = 0; p < f->partitions; ++p) {
        const int c = f->part_class[p];
        const int cbits = f->subclasses[c], csub = (1 << cbits) - 1;
        int cval = 0;
        if (cbits) {
            cval = decode_entry(&v->books[f->masterbook[c]], b);
            if (cval < 0) return false;
        }
        for (int d = 0; d < f->dims[c] && off < 65; ++d) {
            const int book = f->subbook[c][cval & csub];
            cval >>= cbits;
            int val = 0;
            if (book >= 0) {
                val = decode_entry(&v->books[book], b);
                if (val < 0) return false;
            }
            y[off++] = val;
        }
    }
    return !b->over;
}

/* Kurve berechnen und in out (n/2 Werte, vorbelegt mit dem Residuum) multiplizieren. */
static void floor_apply(const vorbis* v, const floor1* f, const int* y_in, float* out, int half) {
    static const int ranges[4] = { 256, 128, 86, 64 };
    const int range = ranges[f->multiplier - 1];
    int fy[65];
    uint8_t step[65];
    fy[0] = y_in[0];
    fy[1] = y_in[1];
    step[0] = step[1] = 1;
    for (int i = 2; i < f->values; ++i) {
        const int lo = f->low[i], hi = f->high[i];
        const int pred = render_point(f->x[lo], fy[lo], f->x[hi], fy[hi], f->x[i]);
        const int val = y_in[i];
        const int highroom = range - pred, lowroom = pred;
        const int room = (highroom < lowroom ? highroom : lowroom) * 2;
        if (val) {
            step[lo] = step[hi] = step[i] = 1;
            if (val >= room) fy[i] = highroom > lowroom ? val - lowroom + pred : pred - val + highroom - 1;
            else fy[i] = (val & 1) ? pred - (val + 1) / 2 : pred + val / 2;
        } else {
            step[i] = 0;
            fy[i] = pred;
        }
    }
    int lx = 0, ly = fy[f->order[0]] * f->multiplier, hx = 0, hy = ly;
    for (int k = 1; k < f->values; ++k) {
        const int i = f->order[k];
        if (!step[i]) continue;
        hy = fy[i] * f->multiplier;
        hx = f->x[i];
        render_line(v, lx, ly, hx, hy, out, half);
        lx = hx;
        ly = hy;
    }
    if (hx < half) render_line(v, hx, hy, half, hy, out, half);
}

static void residue_decode(const vorbis* v, const residue* r, vbits* b, float** vec, const bool* skip, int nch, int half,
                           int* classif, float* interleave) {
    const codebook* cbk = &v->books[r->classbook];
    const int per_word = cbk->dims;
    int chs = nch;
    float* target[MAX_CH];
    bool dnd[MAX_CH];
    uint32_t size = (uint32_t)half;
    if (r->type == 2) {
        bool any = false;
        for (int c = 0; c < nch; ++c) any |= !skip[c];
        if (!any) return;
        size = (uint32_t)(half * nch);
        memset(interleave, 0, sizeof(float) * size);
        target[0] = interleave;
        dnd[0] = false;
        chs = 1;
    } else {
        for (int c = 0; c < nch; ++c) {
            target[c] = vec[c];
            dnd[c] = skip[c];
        }
    }
    const uint32_t begin = r->begin < size ? r->begin : size, end = r->end < size ? r->end : size;
    if (end <= begin) goto deinterleave;
    {
        const int parts = (int)((end - begin) / r->psize);
        for (int pass = 0; pass < 8; ++pass) {
            int pc = 0;
            while (pc < parts) {
                if (pass == 0)
                    for (int c = 0; c < chs; ++c) {
                        if (dnd[c]) continue;
                        int temp = decode_entry(cbk, b);
                        if (temp < 0) goto deinterleave;
                        for (int i = per_word - 1; i >= 0; --i) {
                            if (pc + i < parts) classif[c * parts + pc + i] = temp % r->classes;
                            temp /= r->classes;
                        }
                    }
                for (int i = 0; i < per_word && pc < parts; ++i, ++pc)
                    for (int c = 0; c < chs; ++c) {
                        if (dnd[c]) continue;
                        const int book = r->books[classif[c * parts + pc]][pass];
                        if (book < 0) continue;
                        const codebook* bk = &v->books[book];
                        const uint32_t off = begin + (uint32_t)pc * r->psize;
                        float* t = target[c] + off;
                        if (r->type == 0) {
                            const int stepn = (int)r->psize / bk->dims;
                            for (int j = 0; j < stepn; ++j) {
                                const int e = decode_entry(bk, b);
                                if (e < 0) goto deinterleave;
                                const float* q = bk->vq + (size_t)e * (size_t)bk->dims;
                                for (int d = 0; d < bk->dims; ++d) t[j + d * stepn] += q[d];
                            }
                        } else {
                            for (uint32_t j = 0; j < r->psize;) {
                                const int e = decode_entry(bk, b);
                                if (e < 0) goto deinterleave;
                                const float* q = bk->vq + (size_t)e * (size_t)bk->dims;
                                for (int d = 0; d < bk->dims && j < r->psize; ++d) t[j++] += q[d];
                            }
                        }
                    }
            }
        }
    }
deinterleave:
    if (r->type == 2)
        for (int c = 0; c < nch; ++c)
            for (int i = 0; i < half; ++i) vec[c][i] = interleave[(size_t)i * (size_t)nch + (size_t)c];
}

typedef struct decoder {
    vorbis* v;
    float* pcm[MAX_CH];  /* aktueller Block, gefenstert */
    float* prev[MAX_CH];
    int prev_n;
    float* spec[MAX_CH];
    float* work;
    float* interleave;
    int* classif;
} decoder;

/* Ein Audiopaket → Block in pcm; liefert die Blockgröße oder 0. */
static int audio_packet(decoder* d, const uint8_t* pk, size_t len) {
    vorbis* v = d->v;
    vbits b = { pk, len, 0, false };
    if (vb_read(&b, 1) != 0) return 0;
    const int mode_n = (int)vb_read(&b, ilog((uint32_t)(v->nmodes - 1)));
    if (mode_n >= v->nmodes) return 0;
    const vmode* mode = &v->modes[mode_n];
    const int k = mode->blockflag, n = v->bs[k], half = n / 2;
    int prev_flag = 1, next_flag = 1;
    if (k) {
        prev_flag = (int)vb_read(&b, 1);
        next_flag = (int)vb_read(&b, 1);
    }
    const mapping* m = &v->maps[mode->mapping];
    int floor_y[MAX_CH][65];
    bool used[MAX_CH];
    for (int c = 0; c < v->channels; ++c) {
        const floor1* f = &v->floors[m->floor[m->mux[c]]];
        used[c] = floor_decode(v, f, &b, floor_y[c]);
        memset(d->spec[c], 0, sizeof(float) * (size_t)half);
    }
    bool nonzero[MAX_CH];
    for (int c = 0; c < v->channels; ++c) nonzero[c] = used[c];
    for (int i = 0; i < m->couplings; ++i)
        if (nonzero[m->mag[i]] || nonzero[m->ang[i]]) nonzero[m->mag[i]] = nonzero[m->ang[i]] = true;
    for (int s = 0; s < m->submaps; ++s) {
        float* vec[MAX_CH];
        bool skip[MAX_CH];
        int nch = 0;
        for (int c = 0; c < v->channels; ++c)
            if (m->mux[c] == s) {
                vec[nch] = d->spec[c];
                skip[nch] = !nonzero[c];
                ++nch;
            }
        residue_decode(v, &v->residues[m->residue[s]], &b, vec, skip, nch, half, d->classif, d->interleave);
    }
    for (int i = m->couplings - 1; i >= 0; --i) {
        float* mag = d->spec[m->mag[i]];
        float* ang = d->spec[m->ang[i]];
        for (int j = 0; j < half; ++j) {
            const float M = mag[j], A = ang[j];
            float nm, na;
            if (M > 0) {
                if (A > 0) nm = M, na = M - A;
                else na = M, nm = M + A;
            } else {
                if (A > 0) nm = M, na = M + A;
                else na = M, nm = M - A;
            }
            mag[j] = nm;
            ang[j] = na;
        }
    }
    /* Fenster: Flanken je nach Nachbarblöcken */
    const int bs0 = v->bs[0];
    const int lb = (k && !prev_flag) ? n / 4 - bs0 / 4 : 0, le = (k && !prev_flag) ? n / 4 + bs0 / 4 : half;
    const int rb = (k && !next_flag) ? 3 * n / 4 - bs0 / 4 : half, re = (k && !next_flag) ? 3 * n / 4 + bs0 / 4 : n;
    const float* ls = v->slope[(k && !prev_flag) ? 0 : k];
    const float* rs = v->slope[(k && !next_flag) ? 0 : k];
    for (int c = 0; c < v->channels; ++c) {
        float* out = d->pcm[c];
        if (!used[c] && !nonzero[c]) {
            memset(out, 0, sizeof(float) * (size_t)n);
            continue;
        }
        if (used[c]) floor_apply(v, &v->floors[m->floor[m->mux[c]]], floor_y[c], d->spec[c], half);
        else memset(d->spec[c], 0, sizeof(float) * (size_t)half);
        imdct(v, k, d->spec[c], out, d->work);
        for (int i = 0; i < n; ++i) {
            float w;
            if (i < lb || i >= re) w = 0.0f;
            else if (i < le) w = ls[i - lb];
            else if (i < rb) w = 1.0f;
            else w = rs[re - 1 - i];
            out[i] *= w;
        }
    }
    return n;
}

/* ── Öffnen ───────────────────────────────────────────────────────────── */

typedef struct vorbis_head {
    int channels, rate, bs0, bs1;
} vorbis_head;

static nhal_status parse_ident(const uint8_t* pk, size_t len, vorbis_head* h) {
    if (len < 30 || pk[0] != 1 || memcmp(pk + 1, "vorbis", 6)) return bad("Ogg ohne Vorbis-Kopf");
    if (rd32le(pk + 7) != 0) return bad("Vorbis-Version unbekannt");
    h->channels = pk[11];
    h->rate = (int)rd32le(pk + 12);
    h->bs0 = 1 << (pk[28] & 15);
    h->bs1 = 1 << (pk[28] >> 4);
    if (!h->channels || h->rate <= 0) return bad("Vorbis-Kopf ungültig");
    if (h->bs0 < 64 || h->bs1 > 8192 || h->bs0 > h->bs1) return bad("Vorbis-Blockgrößen ungültig");
    if (h->channels > MAX_CH) return nhal_status_error(NHAL_ERR_UNSUPPORTED, "Vorbis mit mehr als 8 Kanälen");
    return nhal_status_ok();
}

/* Granule der letzten Seite des Stroms (Gesamtlänge); −1 unbekannt. */
static int64_t last_granule(const uint8_t* p, size_t n, uint32_t serial) {
    for (size_t at = n >= 27 ? n - 27 : 0;; --at) {
        int ns;
        size_t body, end;
        if (!memcmp(p + at, "OggS", 4) && page_at(p, n, at, &ns, &body, &end) && rd32le(p + at + 14) == serial) {
            const int64_t g = (int64_t)((uint64_t)rd32le(p + at + 6) | (uint64_t)rd32le(p + at + 10) << 32);
            if (g >= 0) return g;
        }
        if (at == 0) break;
    }
    return -1;
}

nhal_status nhal_vorbis_probe(const uint8_t* p, size_t n, const nhal_allocator* a, nhal_audio_file_info* info) {
    memset(info, 0, sizeof *info);
    info->container = NHAL_AUDIO_CONTAINER_OGG;
    ogg_reader r;
    memset(&r, 0, sizeof r);
    r.p = p;
    r.n = n;
    packet_buf pb = { a, NULL, 0, 0 };
    int64_t g = 0;
    nhal_status s;
    if (!next_packet(&r, &pb, &g)) s = bad("Ogg ohne Pakete");
    else {
        vorbis_head h;
        s = parse_ident(pb.data, pb.len, &h);
        if (s.code == NHAL_OK) {
            info->sample_rate = (uint32_t)h.rate;
            info->channels = (uint32_t)h.channels;
            info->bits_per_sample = 16;
            const int64_t last = last_granule(p, n, r.serial);
            info->frames = last > 0 ? (uint64_t)last : 0;
        }
    }
    if (pb.data) a->free(a->user, pb.data, pb.cap);
    return s;
}

typedef struct vorbis_stream {
    const nhal_allocator* a;
    vorbis v;
    ogg_reader r;
    packet_buf pb;
    decoder d;
    int64_t g;
    uint64_t limit, done;
    float* out; /* höchstens bs1/2 Frames je Block */
} vorbis_stream;

void nhal_vorbis_close(void* state) {
    vorbis_stream* vs = (vorbis_stream*)state;
    if (!vs) return;
    const nhal_allocator* a = vs->a;
    if (vs->pb.data) a->free(a->user, vs->pb.data, vs->pb.cap);
    arena_free(&vs->v.ar);
    a->free(a->user, vs, sizeof *vs);
}

nhal_status nhal_vorbis_open(const uint8_t* p, size_t n, const nhal_allocator* a, void** state) {
    *state = NULL;
    nhal_audio_file_info info;
    nhal_status s = nhal_vorbis_probe(p, n, a, &info);
    if (s.code != NHAL_OK) return s;
    vorbis_stream* vs = (vorbis_stream*)a->alloc(a->user, sizeof *vs, _Alignof(vorbis_stream));
    if (!vs) return nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
    memset(vs, 0, sizeof *vs);
    vs->a = a;
    vorbis* v = &vs->v;
    v->ar.a = a;
    vs->r.p = p;
    vs->r.n = n;
    vs->pb.a = a;
    vs->d.v = v;
    decoder* d = &vs->d;
    vorbis_head h;
    /* drei Köpfe */
    if (!next_packet(&vs->r, &vs->pb, &vs->g)) {
        s = bad("Ogg ohne Pakete");
        goto fail;
    }
    s = parse_ident(vs->pb.data, vs->pb.len, &h);
    if (s.code != NHAL_OK) goto fail;
    v->channels = h.channels;
    v->rate = h.rate;
    v->bs[0] = h.bs0;
    v->bs[1] = h.bs1;
    if (!next_packet(&vs->r, &vs->pb, &vs->g) || vs->pb.len < 7 || vs->pb.data[0] != 3) {
        s = bad("Vorbis: Kommentar-Kopf fehlt");
        goto fail;
    }
    if (!next_packet(&vs->r, &vs->pb, &vs->g)) {
        s = bad("Vorbis: Setup-Kopf fehlt");
        goto fail;
    }
    s = read_setup(v, vs->pb.data, vs->pb.len);
    if (s.code != NHAL_OK) goto fail;
    if (!prepare(v)) goto oom;
    {
        const int big = v->bs[1];
        int max_parts = 1;
        for (int i = 0; i < v->nresidues; ++i) {
            const int parts = (int)((uint32_t)(big / 2 * v->channels) / v->residues[i].psize) + 1;
            if (parts > max_parts) max_parts = parts;
        }
        for (int c = 0; c < v->channels; ++c) {
            d->pcm[c] = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big);
            d->prev[c] = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big);
            d->spec[c] = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big / 2);
            if (!d->pcm[c] || !d->prev[c] || !d->spec[c]) goto oom;
        }
        d->work = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big * 2);
        d->interleave = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big / 2 * (size_t)v->channels);
        d->classif = (int*)arena_alloc(&v->ar, sizeof(int) * (size_t)max_parts * (size_t)v->channels);
        vs->out = (float*)arena_alloc(&v->ar, sizeof(float) * (size_t)big / 2 * (size_t)v->channels);
        if (!d->work || !d->interleave || !d->classif || !vs->out) goto oom;
    }
    vs->limit = info.frames ? info.frames : UINT64_MAX;
    *state = vs;
    return nhal_status_ok();
oom:
    s = nhal_status_error(NHAL_ERR_OUT_OF_MEMORY, "Kein Speicher für Vorbis");
fail:
    nhal_vorbis_close(vs);
    return s;
}

uint32_t nhal_vorbis_next(void* state, const float** pcm) {
    vorbis_stream* vs = (vorbis_stream*)state;
    decoder* d = &vs->d;
    const int nch = vs->v.channels;
    while (vs->done < vs->limit && next_packet(&vs->r, &vs->pb, &vs->g)) {
        const int bn = audio_packet(d, vs->pb.data, vs->pb.len);
        if (!bn) continue;
        uint32_t k = 0;
        if (d->prev_n) {
            /* von der Mitte des vorigen bis zur Mitte dieses Blocks */
            const int start = bn / 4 - d->prev_n / 4, count = d->prev_n / 4 + bn / 4;
            for (int i = 0; i < count && vs->done < vs->limit; ++i, ++vs->done, ++k) {
                const int x = start + i, yv = x - bn / 4 + 3 * d->prev_n / 4;
                for (int c = 0; c < nch; ++c) {
                    float sample = 0.0f;
                    if (x >= 0 && x < bn) sample += d->pcm[c][x];
                    if (yv >= 0 && yv < d->prev_n) sample += d->prev[c][yv];
                    sample = sample > 1.0f ? 1.0f : sample < -1.0f ? -1.0f : sample;
                    vs->out[(size_t)k * (size_t)nch + (size_t)c] = sample;
                }
            }
        }
        for (int c = 0; c < nch; ++c) {
            float* t = d->prev[c];
            d->prev[c] = d->pcm[c];
            d->pcm[c] = t;
        }
        d->prev_n = bn;
        if (k) {
            *pcm = vs->out;
            return k;
        }
    }
    return 0;
}
