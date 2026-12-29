/* Host tests: fake flash with a power cut at every operation. The build under
   test has its fallback in the other slot. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include "guard_core.h"

#define FLASH 0x200000u
#define IMG_N G_SECTOR
#define ID 0x1122334455667788ull       /* build under test */
#define ID_B 0x99aabbccddeeff00ull     /* second build */
#define SEQ0 6u
#define CUT_OPS 6

static uint8_t fl[FLASH], fallback_ref[IMG_N];
static long ops, cut_at;               /* < 0: never */
static jmp_buf cut_jmp;
static int lock_otadata, dead_slots, unlock_works, unlocked, lock_misc, lock_counter;
static int fail_reads;                 /* < 0: all */
static int fallback_whole = 1;         /* fallback image is whole */
static int fallback_slot;
static unsigned rnd_state = 12345;
static int fails;
static long cuts_run;

static unsigned rnd(void) {
    rnd_state = rnd_state * 1103515245u + 12345u;
    return rnd_state >> 8;
}

static int prot(uint32_t a) {
    if (a >= G_OTADATA && a < G_OTADATA + 2 * G_SECTOR) return lock_otadata && !unlocked;
    if (a >= G_SLOT0 && a < G_SLOT1 + G_SLOT_SIZE) return dead_slots;
    if (a >= G_COUNTER && a < G_COUNTER + G_SECTOR && lock_counter) return 1;
    if (a >= G_STATE) return lock_misc;
    return 0;
}

static int f_read(void *c, uint32_t a, void *d, uint32_t n) {
    (void)c;
    if (a + n > FLASH) return -1;
    if (fail_reads) {
        if (fail_reads > 0) fail_reads--;
        return -1;
    }
    memcpy(d, fl + a, n);
    return 0;
}

static int f_prog(void *c, uint32_t a, const void *s, uint32_t n) {
    (void)c;
    if (a + n > FLASH) return -1;
    uint32_t k = n;
    int cut = (ops++ == cut_at);
    if (cut) k = rnd() % (n + 1);                         /* cut after k bytes */
    if (!prot(a)) {
        for (uint32_t i = 0; i < k; i++) fl[a + i] &= ((const uint8_t *)s)[i];
    }
    if (cut) longjmp(cut_jmp, 1);
    return 0;                                             /* locked: ignored silently */
}

static int f_erase(void *c, uint32_t a) {
    (void)c;
    if (a % G_SECTOR || a >= FLASH) return -1;
    int cut = (ops++ == cut_at);
    if (!prot(a)) {
        if (cut) {
            for (uint32_t i = 0; i < G_SECTOR; i++) fl[a + i] = (uint8_t)rnd();   /* half erased */
        } else {
            memset(fl + a, 0xFF, G_SECTOR);
        }
    }
    if (cut) longjmp(cut_jmp, 1);
    return 0;
}

static int f_unlock(void *c) {
    (void)c;
    if (unlock_works) unlocked = 1;
    return 0;
}

static int f_valid(void *c, int slot) {
    (void)c;
    return slot == fallback_slot ? fallback_whole : 1;
}

static guard_hal_t H = { 0, f_read, f_prog, f_erase, f_unlock, f_valid };

#define CHECK(c, ...) \
    do { \
        if (!(c)) { \
            fails++; \
            printf("FAIL %s:%d: ", __func__, __LINE__); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } while (0)

/* 1 = cut happened. A macro because of setjmp. */
#define WITH_CUT(k, stmt) \
    (cuts_run += ((k) >= 0), ops = 0, cut_at = (k), \
     setjmp(cut_jmp) ? (cut_at = -1, 1) : ((stmt), cut_at = -1, 0))

static void put_entry(int sec, uint32_t seq) {
    uint8_t b[32];
    memset(b, 0xFF, 32);
    uint32_t c = guard_crc(seq);
    memcpy(b, &seq, 4);
    memcpy(b + 28, &c, 4);
    memcpy(fl + G_OTADATA + sec * G_SECTOR, b, 32);
}

/* lay: 0 = both entries valid, 1 = only one, 2 = none */
static void setup(int fallback, int lay) {
    memset(fl, 0xFF, FLASH);
    for (int s = 0; s < 2; s++) {
        fl[guard_slot_addr(s)] = G_IMAGE_MAGIC;
        for (uint32_t i = 1; i < IMG_N; i++) fl[guard_slot_addr(s) + i] = (uint8_t)(i * 7 + s);
    }
    memcpy(fallback_ref, fl + guard_slot_addr(fallback), IMG_N);
    int mine = fallback ^ 1;
    uint32_t sm = SEQ0 + ((SEQ0 - 1) % 2 == (uint32_t)mine ? 0 : 1);
    if (lay == 0) {
        put_entry(0, sm - 1);
        put_entry(1, sm);
        if (rnd() & 1) {
            put_entry(1, sm - 1);
            put_entry(0, sm);
        }
    } else if (lay == 1) {
        put_entry(rnd() & 1, sm);
    }
    lock_otadata = dead_slots = unlocked = unlock_works = lock_misc = lock_counter = 0;
    fail_reads = 0;
    fallback_whole = 1;
    fallback_slot = fallback;
    ops = 0;
    cut_at = -1;
}

static int fallback_intact(int fallback) {
    return memcmp(fallback_ref, fl + guard_slot_addr(fallback), IMG_N) == 0;
}

static int header_ok(int slot) {
    return fl[guard_slot_addr(slot)] == G_IMAGE_MAGIC;
}

static void trial_then_keep(int mine) {
    guard_early(&H, mine, ID);
    guard_keep(&H, mine, ID);
}

static void t_crc(void) {
    static const uint32_t ref[][2] = { {2, 0x55F63774u}, {3, 0xED4A5011u}, {4, 0x709D68A8u},
                                       {5, 0xC8210FCDu}, {6, 0xDA94A023u}, {7, 0x6228C746u} };
    for (unsigned i = 0; i < sizeof ref / sizeof ref[0]; i++) {
        CHECK(guard_crc(ref[i][0]) == ref[i][1], "crc(%u) = %08x, expected %08x",
              ref[i][0], guard_crc(ref[i][0]), ref[i][1]);
    }
}

static void t_trial_cuts(int fallback, int lay, long total) {
    int mine = fallback ^ 1;
    for (long k = 0; k < total; k++) {
        for (int rep = 0; rep < 20; rep++) {
            setup(fallback, lay);
            volatile guard_result_t rr = 0;
            int cut = WITH_CUT(k, rr = guard_early(&H, mine, ID));
            int b = guard_boot_slot(&H);
            CHECK(fallback_intact(fallback), "fallback image changed (cut %ld)", k);
            CHECK(b == fallback || b == mine, "no bootable slot after cut %ld", k);
            if (!cut) CHECK(rr == G_TRIAL && b == fallback, "uncut run wrong");
            if (b == mine) {                               /* the guard must finish the job */
                guard_result_t r = guard_early(&H, mine, ID);
                CHECK(r == G_TRIAL && guard_boot_slot(&H) == fallback,
                      "second trial boot after cut %ld: r=%d boots %d", k, r, guard_boot_slot(&H));
            }
        }
    }
}

static void t_trial(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        for (int lay = 0; lay < 3; lay++) {
            int mine = fallback ^ 1;
            if (lay == 2 && mine != 0) continue;
            setup(fallback, lay);
            CHECK(guard_boot_slot(&H) == mine, "setup fallback=%d lay=%d boots %d",
                  fallback, lay, guard_boot_slot(&H));
            guard_result_t r = guard_early(&H, mine, ID);
            CHECK(r == G_TRIAL, "fallback=%d lay=%d result %d", fallback, lay, r);
            CHECK(guard_boot_slot(&H) == fallback, "trial did not revert (fallback=%d lay=%d)", fallback, lay);
            t_trial_cuts(fallback, lay, ops);
        }
    }
}

static void t_keep_cuts(int fallback, int lay, long total) {
    int mine = fallback ^ 1;
    for (long k = 0; k < total; k++) {
        for (int rep = 0; rep < 20; rep++) {
            setup(fallback, lay);
            guard_early(&H, mine, ID);
            WITH_CUT(k, guard_keep(&H, mine, ID));
            int b = guard_boot_slot(&H);
            CHECK(fallback_intact(fallback) && (b == fallback || b == mine), "after cut %ld in keep", k);
            if (b == fallback) {
                CHECK(!guard_is_kept(&H, ID),
                      "cut %ld in keep: the fallback boots but the image is recorded as kept", k);
            }
            if (b == mine) {
                guard_result_t r = guard_early(&H, mine, ID);
                CHECK(r == G_TRIAL || r == G_KEPT, "boot after cut keep gives %d", r);
                if (r == G_TRIAL) CHECK(guard_boot_slot(&H) == fallback, "trial after cut keep did not revert");
            }
        }
    }
}

static void t_keep(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        for (int lay = 0; lay < 2; lay++) {
            int mine = fallback ^ 1;
            setup(fallback, lay);
            CHECK(guard_early(&H, mine, ID) == G_TRIAL, "trial");
            ops = 0;
            CHECK(guard_keep(&H, mine, ID) == 0, "keep failed");
            long total = ops;
            CHECK(guard_boot_slot(&H) == mine, "keep does not select this image");
            CHECK(guard_early(&H, mine, ID) == G_KEPT, "boot after keep is not a kept one");
            t_keep_cuts(fallback, lay, total);
        }
    }
}

static void t_escape_cuts(int fallback, long total) {
    int mine = fallback ^ 1;
    for (long k = 0; k < total; k++) {
        for (int rep = 0; rep < 10; rep++) {
            setup(fallback, 0);
            trial_then_keep(mine);
            for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) guard_early(&H, mine, ID);
            WITH_CUT(k, guard_early(&H, mine, ID));
            int b = guard_boot_slot(&H);
            CHECK(fallback_intact(fallback) && (b == fallback || b == mine), "after cut %ld in escape", k);
            if (b == mine) {
                /* a cut after the first step needs a full run again */
                guard_result_t r = G_KEPT;
                for (int i = 0; i < G_ESCAPE_BOOTS && guard_boot_slot(&H) == mine; i++) {
                    r = guard_early(&H, mine, ID);
                }
                CHECK((r == G_ESCAPED || r == G_TRIAL) && guard_boot_slot(&H) == fallback,
                      "cycling on after cut %ld: r=%d boots %d", k, r, guard_boot_slot(&H));
            }
        }
    }
}

static void t_escape(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        setup(fallback, 0);
        trial_then_keep(mine);
        for (int i = 0; i < 2; i++) CHECK(guard_early(&H, mine, ID) == G_KEPT, "short boot %d", i);
        guard_survived(&H);                                /* resets the run */
        for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) {
            CHECK(guard_early(&H, mine, ID) == G_KEPT, "short boot %d after a good one", i);
        }
        CHECK(guard_boot_slot(&H) == mine, "still this image before the last short boot");
        ops = 0;
        CHECK(guard_early(&H, mine, ID) == G_ESCAPED, "fifth short boot did not escape");
        long total = ops;
        CHECK(guard_boot_slot(&H) == fallback, "escape did not select the fallback");
        CHECK(!guard_is_kept(&H, ID), "escape left the image kept");
        t_escape_cuts(fallback, total);
    }
}

/* Both slots kept: five short boots of A must leave B running and kept. */
static void both_kept(int a) {
    int b = a ^ 1;
    setup(b, 0);
    /* B kept earlier */
    guard_point_at(&H, b);
    guard_early(&H, b, ID_B);
    guard_keep(&H, b, ID_B);
    guard_survived(&H);
    /* A installed, kept, survived */
    guard_point_at(&H, a);
    guard_early(&H, a, ID);
    guard_keep(&H, a, ID);
    guard_survived(&H);
}

/* returns the slot that ran */
static int short_boot(int a, guard_result_t *res) {
    int s = guard_boot_slot(&H);
    guard_result_t r = guard_early(&H, s, s == a ? ID : ID_B);
    if (r == G_ESCAPED) {
        s = guard_boot_slot(&H);
        r = guard_early(&H, s, s == a ? ID : ID_B);
    }
    if (res) *res = r;
    return s;
}

static void t_escape_both_kept(void) {
    for (int a = 0; a < 2; a++) {
        int b = a ^ 1;
        guard_result_t r = G_STUCK;
        both_kept(a);
        for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) {
            CHECK(short_boot(a, &r) == a && r == G_KEPT, "short boot %d of A", i);
        }
        ops = 0;
        int s = short_boot(a, &r);
        long total = ops;
        CHECK(s == b && r == G_KEPT, "after A's fifth short boot: slot %d result %d, wanted B kept", s, r);
        CHECK(guard_boot_slot(&H) == b && guard_is_kept(&H, ID_B) && !guard_is_kept(&H, ID),
              "B selected and kept, A not");
        guard_survived(&H);
        for (int i = 0; i < 3; i++) {
            CHECK(short_boot(a, &r) == b && r == G_KEPT, "B keeps running, short boot %d", i);
        }
        /* B must not inherit the short boots of A */
        both_kept(a);
        for (int i = 0; i < G_ESCAPE_BOOTS - 2; i++) short_boot(a, &r);
        CHECK(guard_go_previous(&H, a, ID) == 0, "go previous");
        for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) {
            CHECK(short_boot(a, &r) == b && r == G_KEPT, "B after go-previous, short boot %d: result %d", i, r);
        }
        /* cut anywhere: B runs within six power cycles */
        for (long k = 0; k < total; k++) {
            for (int rep = 0; rep < 4; rep++) {
                both_kept(a);
                for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) short_boot(a, &r);
                WITH_CUT(k, short_boot(a, &r));
                int seen_b = 0;
                for (int i = 0; i < 6 && !seen_b; i++) seen_b = short_boot(a, &r) == b;
                CHECK(seen_b, "after cut %ld in the escape, B never ran in six power cycles", k);
                CHECK(header_ok(0) && header_ok(1), "an image header was spoiled after cut %ld", k);
            }
        }
    }
}

static void t_go_previous(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        setup(fallback, 0);
        trial_then_keep(mine);
        ops = 0;
        CHECK(guard_go_previous(&H, mine, ID) == 0 && guard_boot_slot(&H) == fallback, "go-previous");
        long total = ops;
        CHECK(!guard_is_kept(&H, ID), "go-previous left the image kept");
        for (long k = 0; k < total; k++) {
            for (int rep = 0; rep < 10; rep++) {
                setup(fallback, 0);
                trial_then_keep(mine);
                WITH_CUT(k, guard_go_previous(&H, mine, ID));
                int b = guard_boot_slot(&H);
                CHECK(fallback_intact(fallback) && (b == fallback || b == mine),
                      "after cut %ld in go-previous", k);
            }
        }
    }
}

static void t_locked(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        setup(fallback, 0);                                /* locked, unlock works */
        lock_otadata = 1;
        unlock_works = 1;
        CHECK(guard_early(&H, mine, ID) == G_TRIAL && guard_boot_slot(&H) == fallback && header_ok(mine),
              "unlock path");
        setup(fallback, 0);                                /* locked, unlock fails */
        lock_otadata = 1;
        CHECK(guard_early(&H, mine, ID) == G_ESCAPED && guard_boot_slot(&H) == fallback
              && fl[guard_slot_addr(mine)] == 0x00, "header path: must ask for a restart, not run on");
        CHECK(fallback_intact(fallback), "fallback image changed on header path");
        CHECK(guard_keep(&H, mine, ID) != 0, "keep must refuse an image with a spoiled header");
        setup(fallback, 0);                                /* nothing writable */
        lock_otadata = 1;
        dead_slots = 1;
        CHECK(guard_early(&H, mine, ID) == G_STUCK && guard_boot_slot(&H) == mine, "stuck must be reported");
        setup(fallback, 0);                                /* no fallback */
        fl[guard_slot_addr(fallback)] = 0x00;
        CHECK(guard_early(&H, mine, ID) == G_NO_FALLBACK && guard_boot_slot(&H) == mine, "no-fallback");
    }
}

static void t_wear(void) {
    setup(1, 0);
    trial_then_keep(0);
    int bad = 0;
    for (int i = 0; i < 40000; i++) {                      /* wraps the counter */
        if (guard_early(&H, 0, ID) != G_KEPT) bad++;
        if (i % 3) guard_survived(&H);
    }
    CHECK(bad == 0 && guard_boot_slot(&H) == 0, "long run: %d unexpected results", bad);
}

static long cut_if(int yes) {
    return yes ? (long)(rnd() % CUT_OPS) : -1;
}

/* random boots, keeps, installs and power cuts */
static void t_fuzz(void) {
    for (int round = 0; round < 3000; round++) {
        int fallback = rnd() & 1, mine = fallback ^ 1;
        setup(fallback, rnd() % 2);
        for (int step = 0; step < 40; step++) {
            int b = guard_boot_slot(&H);
            CHECK(b == fallback || b == mine, "fuzz: nothing bootable");
            CHECK(fallback_intact(fallback), "fuzz: fallback image changed");
            if (fails) return;
            if (b == fallback) {                           /* install again */
                if (!header_ok(mine)) break;               /* cannot start any more */
                guard_point_at(&H, mine);
                continue;
            }
            volatile guard_result_t r = 0;
            long k = cut_if(rnd() % 4 == 0);
            if (WITH_CUT(k, r = guard_early(&H, mine, ID))) continue;
            CHECK(r != G_STUCK && r != G_NO_FALLBACK, "fuzz: result %d", r);
            if (r == G_TRIAL || r == G_ESCAPED) {
                CHECK(guard_boot_slot(&H) == fallback, "fuzz: %d but next boot is not the fallback", r);
            }
            if (r == G_ESCAPED) continue;
            switch (rnd() % 5) {
            case 0:
                k = cut_if(rnd() & 1);
                WITH_CUT(k, guard_keep(&H, mine, ID));
                break;
            case 1:
                k = cut_if(rnd() & 1);
                WITH_CUT(k, guard_go_previous(&H, mine, ID));
                break;
            case 2:
                if (r == G_KEPT) guard_survived(&H);
                break;
            default:
                break;                                     /* short boot */
            }
        }
    }
}

/* after a cut the build must be on trial again */
static void edge_cut_go_previous(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        for (long k = 0; k < 8; k++) {
            for (int rep = 0; rep < 30; rep++) {
                int mine = fallback ^ 1;
                setup(fallback, 0);
                trial_then_keep(mine);
                guard_early(&H, mine, ID);
                guard_survived(&H);
                if (!WITH_CUT(k, guard_go_previous(&H, mine, ID))) continue;
                if (guard_boot_slot(&H) != fallback) continue;
                guard_point_at(&H, mine);
                guard_result_t r = guard_early(&H, mine, ID);
                CHECK(r == G_TRIAL && guard_boot_slot(&H) == fallback,
                      "cut %ld in go-previous, then selected again: result %d", k, r);
            }
        }
    }
}

/* no false escape */
static void edge_garbage_counter(void) {
    for (int trial = 0; trial < 300; trial++) {
        setup(1, 0);
        trial_then_keep(0);
        for (uint32_t i = 0; i < G_SECTOR; i++) fl[G_COUNTER + i] = (uint8_t)rnd();
        int falsep = 0;
        for (int i = 0; i < 30; i++) {
            if (guard_early(&H, 0, ID) != G_KEPT) falsep++;
            guard_survived(&H);
        }
        CHECK(falsep == 0, "garbage counter: %d false results while every boot survived", falsep);
        int n = 0;
        guard_result_t r = G_KEPT;
        while (n < 20 && r == G_KEPT) {
            r = guard_early(&H, 0, ID);
            n++;
        }
        CHECK(r == G_ESCAPED && n == G_ESCAPE_BOOTS, "garbage counter: escape after %d short boots, result %d", n, r);
        CHECK(guard_counter_ok(&H) || r == G_ESCAPED, "counter not well-formed");
    }
}

/* retried; unreadable flash is STUCK */
static void edge_read_errors(void) {
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        setup(fallback, 0);
        fail_reads = 2;
        CHECK(guard_early(&H, mine, ID) == G_TRIAL && guard_boot_slot(&H) == fallback,
              "two failed reads must be retried");
        setup(fallback, 0);
        fail_reads = -1;
        guard_result_t r = guard_early(&H, mine, ID);
        fail_reads = 0;
        CHECK(r == G_STUCK, "unreadable flash gives %d, want STUCK", r);
        CHECK(guard_boot_slot(&H) == mine && fallback_intact(fallback), "unreadable flash: something was written");
    }
}

/* nothing may be written */
static void edge_bad_slot(void) {
    static uint8_t snap[FLASH];
    for (int bad = -2; bad <= 3; bad++) {
        if (bad == 0 || bad == 1) continue;
        setup(0, 0);
        memcpy(snap, fl, FLASH);
        CHECK(guard_early(&H, bad, ID) == G_STUCK, "slot %d: early", bad);
        CHECK(guard_keep(&H, bad, ID) != 0 && guard_go_previous(&H, bad, ID) != 0 && guard_point_at(&H, bad) != 0,
              "slot %d accepted", bad);
        CHECK(memcmp(snap, fl, FLASH) == 0, "slot %d: flash was written", bad);
    }
}

/* one record only */
static void edge_keep_twice(void) {
    static const uint8_t id_bytes[8] = { 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
    setup(0, 0);
    guard_early(&H, 1, ID);
    for (int i = 0; i < 600; i++) CHECK(guard_keep(&H, 1, ID) == 0, "repeat keep %d", i);
    int recs = 0;
    for (uint32_t i = 0; i < G_SECTOR; i += 8) {
        if (memcmp(fl + G_STATE + i, id_bytes, 8) == 0) recs++;
    }
    CHECK(recs == 1, "%d keep records after 600 keeps", recs);
}

static void edge_unwritable(void) {
    /* no counter: keep refused */
    setup(0, 0);
    lock_misc = 1;
    CHECK(guard_early(&H, 1, ID) == G_TRIAL, "trial with misc1 locked");
    CHECK(guard_keep(&H, 1, ID) != 0, "keep accepted although the boot counter cannot be written");
    CHECK(guard_boot_slot(&H) == 0 && !guard_is_kept(&H, ID), "refused keep left this image selected");
    setup(0, 0);
    lock_counter = 1;
    CHECK(guard_early(&H, 1, ID) == G_TRIAL, "trial with the counter sector locked");
    CHECK(guard_keep(&H, 1, ID) != 0 && guard_boot_slot(&H) == 0 && !guard_is_kept(&H, ID),
          "keep accepted although only the boot counter is unwritable");
    /* only with a whole fallback */
    setup(0, 0);
    lock_otadata = 1;
    fallback_whole = 0;
    CHECK(guard_early(&H, 1, ID) == G_STUCK && header_ok(1),
          "own header spoiled although the fallback is not a whole image");
    /* nothing removable: runs on */
    setup(0, 0);
    trial_then_keep(1);
    for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) guard_early(&H, 1, ID);
    lock_otadata = 1;
    dead_slots = 1;
    guard_result_t r = guard_early(&H, 1, ID);
    CHECK(r == G_STUCK || r == G_KEPT, "escape with nothing writable gives %d", r);
    CHECK(guard_boot_slot(&H) == 1, "boot target changed although nothing was writable");
}

/* refused, nothing changed */
static void edge_go_previous_refused(void) {
    static uint8_t snap[FLASH];
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        for (int kind = 0; kind < 2; kind++) {
            setup(fallback, 0);
            trial_then_keep(mine);
            guard_early(&H, mine, ID);                     /* not survived yet */
            if (kind == 0) memset(fl + guard_slot_addr(fallback), 0xFF, IMG_N);   /* empty slot */
            else fallback_whole = 0;                       /* damaged image */
            memcpy(snap, fl, FLASH);
            CHECK(guard_go_previous(&H, mine, ID) != 0, "go-previous accepted (kind %d)", kind);
            CHECK(memcmp(snap, fl, FLASH) == 0, "refused go-previous wrote to flash (kind %d)", kind);
            CHECK(guard_is_kept(&H, ID) && guard_boot_slot(&H) == mine, "refused go-previous lost the keep");
        }
    }
}

/* an image that runs on keeps its header */
static void edge_runs_on_with_header(void) {
    for (int m = 0; m < 128; m++) {
        int fallback = m & 1, mine = fallback ^ 1;
        setup(fallback, 0);
        if (m & 2) trial_then_keep(mine);
        lock_otadata = !!(m & 4);
        unlock_works = !!(m & 8);
        dead_slots = !!(m & 16);
        lock_misc = !!(m & 32);
        lock_counter = !!(m & 64);
        guard_result_t r = guard_early(&H, mine, ID);
        if (r == G_ESCAPED) {
            CHECK(guard_boot_slot(&H) == fallback, "escaped, but the fallback does not start (case %d)", m);
            continue;
        }
        CHECK(header_ok(mine), "runs on without a header (case %d, result %d)", m, r);
        guard_keep(&H, mine, ID);
        CHECK(header_ok(mine), "keep spoiled the header of the running image (case %d)", m);
    }
}

/* failed keep: header whole, next boot is a trial */
static int record_dead;
static int f_prog_no_record(void *c, uint32_t a, const void *s, uint32_t n) {
    if (record_dead && a >= G_STATE && a < G_STATE + G_SECTOR) {
        if (record_dead == 2) lock_otadata = 1;            /* otadata fails too */
        return -1;
    }
    return f_prog(c, a, s, n);
}

static void edge_keep_record_fails(void) {
    guard_hal_t h = H;
    h.prog = f_prog_no_record;
    for (int fallback = 0; fallback < 2; fallback++) {
        int mine = fallback ^ 1;
        setup(fallback, 0);
        guard_early(&h, mine, ID);
        record_dead = 2;
        CHECK(guard_keep(&h, mine, ID) != 0, "keep accepted without a record");
        record_dead = 0;
        CHECK(header_ok(mine) && fallback_intact(fallback), "failed keep spoiled an image");
        lock_otadata = 0;
        if (guard_boot_slot(&H) == mine) {
            CHECK(guard_early(&H, mine, ID) == G_TRIAL && guard_boot_slot(&H) == fallback,
                  "start after a failed keep is not a trial");
        }
    }
}

/* failed keep selects the fallback again */
static void edge_keep_record_fails_reverts(void) {
    for (int m = 0; m < 4; m++) {
        int fallback = m & 1, mine = fallback ^ 1;
        setup(fallback, 0);
        guard_early(&H, mine, ID);
        if (m & 2) fl[guard_slot_addr(fallback)] = 0x00;
        /* counter stays writable */
        guard_hal_t h = H;
        h.prog = f_prog_no_record;
        record_dead = 1;
        CHECK(guard_keep(&h, mine, ID) != 0, "keep accepted without a record (case %d)", m);
        record_dead = 0;
        CHECK(header_ok(mine) && !guard_is_kept(&H, ID), "failed keep: header or record (case %d)", m);
        guard_entry_t e[2];
        guard_read_entries(&H, e);
        CHECK(guard_pick(e) == ((m & 2) ? mine : fallback), "failed keep selects slot %d (case %d)", guard_pick(e), m);
    }
}

/* must be reported, so that the caller restarts */
static void edge_let_go_without_otadata(void) {
    for (int m = 0; m < 8; m++) {
        int fallback = m & 1, mine = fallback ^ 1, by_hand = m & 2, nothing_works = m & 4;
        setup(fallback, 0);
        trial_then_keep(mine);
        if (!by_hand) {
            for (int i = 0; i < G_ESCAPE_BOOTS - 1; i++) guard_early(&H, mine, ID);
        }
        lock_otadata = 1;
        dead_slots = !!nothing_works;
        int let_go = by_hand ? guard_go_previous(&H, mine, ID) == 0 : guard_early(&H, mine, ID) == G_ESCAPED;
        if (nothing_works) {
            CHECK(!let_go && header_ok(mine) && guard_boot_slot(&H) == mine, "reported as done (case %d)", m);
        } else {
            CHECK(let_go && !header_ok(mine) && guard_boot_slot(&H) == fallback, "not reported (case %d)", m);
        }
        CHECK(fallback_intact(fallback), "fallback image changed (case %d)", m);
    }
}

static void t_edge_cases(void) {
    edge_cut_go_previous();
    edge_garbage_counter();
    edge_read_errors();
    edge_bad_slot();
    edge_keep_twice();
    edge_unwritable();
    edge_go_previous_refused();
    edge_runs_on_with_header();
    edge_keep_record_fails();
    edge_keep_record_fails_reverts();
    edge_let_go_without_otadata();
}

int main(void) {
    t_crc();
    t_trial();
    t_keep();
    t_escape();
    t_escape_both_kept();
    t_go_previous();
    t_locked();
    t_wear();
    t_fuzz();
    t_edge_cases();
    printf("power cuts injected: %ld\n", cuts_run);
    printf(fails ? "%d FAILURES\n" : "all guard tests passed\n", fails);
    return fails != 0;
}
