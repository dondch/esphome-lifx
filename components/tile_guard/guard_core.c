#include "guard_core.h"

#define SLOT_OK(s) ((s) == 0 || (s) == 1)
#define SLOT_OF_SEQ(seq) ((int)(((seq) - 1) % 2))
#define ENTRY_LEN 32u                  /* seq at 0, CRC at 28 */
#define ENTRY_CRC 28u
#define SEQ_BLANK 0xFFFFFFFFu
#define SEQ_LIMIT 0xFFFFFFF0u
#define READ_TRIES 3

uint32_t guard_crc(uint32_t seq) {
    uint32_t c = 0;                    /* same as zlib crc32 */
    const uint8_t b[4] = { (uint8_t)seq, (uint8_t)(seq >> 8), (uint8_t)(seq >> 16), (uint8_t)(seq >> 24) };
    for (int i = 0; i < 4; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

static uint32_t rd32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static int rd(const guard_hal_t *h, uint32_t a, void *d, uint32_t n) {
    for (int t = 0; t < READ_TRIES; t++) {
        if (h->read(h->ctx, a, d, n) == 0) return 0;
    }
    return -1;
}

static uint32_t entry_addr(int sector) {
    return G_OTADATA + (uint32_t)sector * G_SECTOR;
}

int guard_read_entries(const guard_hal_t *h, guard_entry_t e[2]) {
    for (int i = 0; i < 2; i++) {
        uint8_t b[ENTRY_LEN];
        if (rd(h, entry_addr(i), b, ENTRY_LEN)) return -1;
        e[i].seq = rd32(b);
        e[i].crc = rd32(b + ENTRY_CRC);
        e[i].valid = e[i].seq != SEQ_BLANK && e[i].crc == guard_crc(e[i].seq);
    }
    return 0;
}

/* Bootloader rule: highest valid seq wins, slot = (seq - 1) % 2, else slot 0. */
int guard_pick(const guard_entry_t e[2]) {
    uint32_t s;
    if (e[0].valid && e[1].valid) s = e[0].seq > e[1].seq ? e[0].seq : e[1].seq;
    else if (e[0].valid) s = e[0].seq;
    else if (e[1].valid) s = e[1].seq;
    else return 0;
    return SLOT_OF_SEQ(s);
}

/* 1 yes, 0 no, -1 read error */
static int image_magic(const guard_hal_t *h, int slot) {
    uint8_t m = 0;
    if (!SLOT_OK(slot)) return -1;
    if (rd(h, guard_slot_addr(slot), &m, 1)) return -1;
    return m == G_IMAGE_MAGIC;
}

/* The bootloader skips an invalid image. */
int guard_boot_slot(const guard_hal_t *h) {
    guard_entry_t e[2];
    if (guard_read_entries(h, e)) return -1;
    int s = guard_pick(e);
    int a = image_magic(h, s), b = image_magic(h, s ^ 1);
    if (a < 0 || b < 0) return -1;
    if (!a && b) s ^= 1;
    return s;
}

static int picks(const guard_hal_t *h, int slot) {
    guard_entry_t e[2];
    return guard_read_entries(h, e) == 0 && guard_pick(e) == slot;
}

/* Safe against a power cut at any point: old or new selection, never none. */
static int point_at_once(const guard_hal_t *h, int slot) {
    guard_entry_t e[2];
    if (guard_read_entries(h, e)) return -1;
    if (guard_pick(e) == slot) return 0;
    int sel = -1;
    if (e[0].valid && e[1].valid) sel = e[0].seq > e[1].seq ? 0 : 1;
    else if (e[0].valid) sel = 0;
    else if (e[1].valid) sel = 1;
    if (sel >= 0) {
        int other = sel ^ 1;
        /* quick path: spoil the selecting entry, the other one wins */
        if (e[other].valid && SLOT_OF_SEQ(e[other].seq) == slot) {
            uint8_t z[4] = { 0, 0, 0, 0 };
            if (e[sel].crc == 0) {                        /* cannot be spoiled */
                if (h->erase(h->ctx, entry_addr(sel))) return -1;
            } else if (h->prog(h->ctx, entry_addr(sel) + ENTRY_CRC, z, 4)) {
                return -1;
            }
            return picks(h, slot) ? 0 : -1;
        }
    }
    /* general path: higher seq into the unused sector */
    uint32_t top = 0;
    if (e[0].valid && e[0].seq > top) top = e[0].seq;
    if (e[1].valid && e[1].seq > top) top = e[1].seq;
    if (top >= SEQ_LIMIT) return -1;                      /* out of numbers */
    uint32_t seq = top + 1;
    if (SLOT_OF_SEQ(seq) != slot) seq++;
    int tgt = sel >= 0 ? (sel ^ 1) : 0;
    uint8_t b[ENTRY_LEN];
    for (unsigned i = 0; i < ENTRY_LEN; i++) b[i] = 0xFF;
    wr32(b, seq);
    wr32(b + ENTRY_CRC, guard_crc(seq));
    if (h->erase(h->ctx, entry_addr(tgt))) return -1;
    if (h->prog(h->ctx, entry_addr(tgt), b, ENTRY_LEN)) return -1;
    return picks(h, slot) ? 0 : -1;
}

int guard_point_at(const guard_hal_t *h, int slot) {
    if (!SLOT_OK(slot)) return -1;
    if (point_at_once(h, slot) == 0) return 0;
    if (h->unlock && h->unlock(h->ctx) == 0 && point_at_once(h, slot) == 0) return 0;
    return picks(h, slot) ? 0 : -1;
}

/* Keep records: 8-byte build ids. FF = blank, 00 = removed. */
#define REC_LEN 8u
#define REC_N (G_SECTOR / REC_LEN)
#define REC_BLANK (~0ull)

static uint64_t rd64(const uint8_t *p) {
    return rd32(p) | (uint64_t)rd32(p + 4) << 32;
}

/* 1 kept, 0 not, -1 read error */
static int kept(const guard_hal_t *h, uint64_t id) {
    uint8_t b[64];
    for (uint32_t off = 0; off < G_SECTOR; off += sizeof b) {
        if (rd(h, G_STATE + off, b, sizeof b)) return -1;
        for (unsigned i = 0; i < sizeof b; i += REC_LEN) {
            if (rd64(b + i) == id) return 1;
        }
    }
    return 0;
}

int guard_is_kept(const guard_hal_t *h, uint64_t id) {
    return kept(h, id) == 1;
}

static int record_keep(const guard_hal_t *h, uint64_t id) {
    uint8_t b[REC_LEN], w[REC_LEN];
    if (id == REC_BLANK || id == 0) return -1;            /* reserved values */
    int c = kept(h, id);
    if (c) return c == 1 ? 0 : -1;
    wr32(w, (uint32_t)id);
    wr32(w + 4, (uint32_t)(id >> 32));
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < REC_N; i++) {
            if (rd(h, G_STATE + i * REC_LEN, b, REC_LEN)) return -1;
            if (rd64(b) == REC_BLANK) {
                if (h->prog(h->ctx, G_STATE + i * REC_LEN, w, REC_LEN)) return -1;
                return kept(h, id) == 1 ? 0 : -1;
            }
        }
        if (h->erase(h->ctx, G_STATE)) return -1;         /* full: start over */
    }
    return -1;
}

/* 0 = verified gone */
static int unkeep(const guard_hal_t *h, uint64_t id) {
    uint8_t b[REC_LEN], z[REC_LEN] = { 0 };
    for (uint32_t i = 0; i < REC_N; i++) {
        if (rd(h, G_STATE + i * REC_LEN, b, REC_LEN)) return -1;
        if (rd64(b) == id) h->prog(h->ctx, G_STATE + i * REC_LEN, z, REC_LEN);
    }
    if (kept(h, id) == 0) return 0;
    if (h->erase(h->ctx, G_STATE)) return -1;             /* drop all records */
    return kept(h, id) == 0 ? 0 : -1;
}

/* Boot counter: two bits per boot, cleared for "started" and "survived". */
#define BOOTS_N (G_SECTOR * 4)

/* Boots so far, -1 if malformed; *run = short boots in a row. */
static long counter_scan(const guard_hal_t *h, unsigned *run) {
    uint8_t b[64];
    long n = 0;
    unsigned r = 0;
    int ended = 0;
    for (uint32_t off = 0; off < G_SECTOR; off += sizeof b) {
        if (rd(h, G_COUNTER + off, b, sizeof b)) return -1;
        for (unsigned i = 0; i < sizeof b * 4; i++) {
            int started = !((b[i / 4] >> ((i % 4) * 2)) & 1);
            int survived = !((b[i / 4] >> ((i % 4) * 2 + 1)) & 1);
            if (ended) {
                if (started || survived) return -1;
                continue;
            }
            if (!started) {
                if (survived) return -1;
                ended = 1;
                continue;
            }
            n++;
            r = survived ? 0 : r + 1;
        }
    }
    if (run) *run = r;
    return n;
}

static int bit_clear(const guard_hal_t *h, uint32_t n) {
    uint8_t v = (uint8_t)~(1u << (n % 8)), back = 0xFF;
    if (h->prog(h->ctx, G_COUNTER + n / 8, &v, 1)) return -1;
    if (rd(h, G_COUNTER + n / 8, &back, 1)) return -1;
    return (back >> (n % 8)) & 1 ? -1 : 0;                /* verify */
}

/* Short boots in a row with this one, 0 = write failed. */
static unsigned boot_started(const guard_hal_t *h) {
    unsigned run = 0;
    long n = counter_scan(h, &run);
    if (n < 0 || n >= (long)BOOTS_N) {
        if (h->erase(h->ctx, G_COUNTER)) return 0;
        n = counter_scan(h, &run);
        if (n != 0) return 0;
        run = 0;
    }
    if (bit_clear(h, 2 * (uint32_t)n)) return 0;
    return run + 1;
}

void guard_survived(const guard_hal_t *h) {
    long n = counter_scan(h, 0);
    if (n > 0) bit_clear(h, 2 * (uint32_t)(n - 1) + 1);
}

int guard_counter_ok(const guard_hal_t *h) {
    unsigned run = 0;
    return counter_scan(h, &run) > 0;
}

/* 0 = done. 1 = done by spoiling the own header: restart at once, only the other image can boot. */
static int to_other(const guard_hal_t *h, int my_slot) {
    if (!SLOT_OK(my_slot)) return -1;
    int other = my_slot ^ 1;
    if (image_magic(h, other) != 1) return -1;
    if (guard_point_at(h, other) == 0) return 0;
    /* last resort, only with a whole image in the other slot */
    if (h->image_valid && h->image_valid(h->ctx, other) != 1) return -1;
    uint8_t z = 0;
    h->prog(h->ctx, guard_slot_addr(my_slot), &z, 1);
    return guard_boot_slot(h) == other ? 1 : -1;
}

guard_result_t guard_early(const guard_hal_t *h, int my_slot, uint64_t my_id) {
    if (!SLOT_OK(my_slot)) return G_STUCK;
    int other = image_magic(h, my_slot ^ 1), mine = image_magic(h, my_slot), k = kept(h, my_id);
    if (other < 0 || mine < 0 || k < 0) return G_STUCK;
    if (other == 0) return G_NO_FALLBACK;
    if (k == 1 && mine == 1) {
        unsigned run = boot_started(h);
        if (run >= G_ESCAPE_BOOTS) {
            /* First: both slots share the counter, so the other build must not inherit this run. */
            guard_survived(h);
            if (unkeep(h, my_id)) return G_KEPT;
            return to_other(h, my_slot) >= 0 ? G_ESCAPED : G_STUCK;
        }
        return G_KEPT;
    }
    int r = to_other(h, my_slot);
    return r == 0 ? G_TRIAL : r == 1 ? G_ESCAPED : G_STUCK;
}

int guard_keep(const guard_hal_t *h, int my_slot, uint64_t my_id) {
    if (!SLOT_OK(my_slot)) return -1;
    if (image_magic(h, my_slot) != 1) return -1;
    /* without the counter there is no way out later */
    if (boot_started(h) == 0) return -1;
    guard_survived(h);
    unsigned run = 99;                                    /* must be overwritten */
    if (counter_scan(h, &run) <= 0 || run != 0) return -1;
    if (guard_point_at(h, my_slot)) return -1;            /* first: a cut here leaves a trial */
    if (record_keep(h, my_id)) {
        /* back to a trial; this image runs on, so its header stays */
        if (image_magic(h, my_slot ^ 1) == 1) guard_point_at(h, my_slot ^ 1);
        return -1;
    }
    return guard_boot_slot(h) == my_slot ? 0 : -1;
}

int guard_go_previous(const guard_hal_t *h, int my_slot, uint64_t my_id) {
    if (!SLOT_OK(my_slot)) return -1;
    /* refuse before changing anything */
    if (image_magic(h, my_slot ^ 1) != 1) return -1;
    if (h->image_valid && h->image_valid(h->ctx, my_slot ^ 1) != 1) return -1;
    guard_survived(h);                 /* the other build must not inherit this run */
    if (unkeep(h, my_id)) return -1;   /* last: a cut here leaves a trial */
    return to_other(h, my_slot) >= 0 ? 0 : -1;
}
