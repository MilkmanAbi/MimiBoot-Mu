/*
 * Host test: drivers/flash/stm32-flash.c against models of ST's three flash
 * controllers, written from the reference manuals (RM0008, RM0090, RM0351,
 * RM0444). tests/test_sim_flash.py builds one per controller and geometry with
 * -DSLY_HOST_SIM and the defines MuConfigurator generates for such a chip.
 *
 * The model is strict where a chip would misbehave, silently or not:
 *   - registers written while locked, while busy, or with a wrong key
 *   - programming with the wrong width or PSIZE, without PG, or over data
 *     (ECC parts: any second write to a double-word)
 *   - an erase of a sector or page number that doesn't exist
 *   - the data cache on while the flash is being written (errata), or a cache
 *     reset while it is on
 * It keeps a data cache that goes stale on an erase, as the real ones do, and
 * the Cortex-M7's (SIM_L1), which misses programming too.
 * L4/G0/G4: a double-word can fail its ECC (a torn write): reading it sets
 * ECCD and takes the NMI there and then, which asks mcu_flash_nmi(); an NMI
 * the driver doesn't claim is what resets a real board.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sly/kernel.h"
#include "sly/soc.h"

#define BASE    SLY_FLASH_BASE
#define SIZE    SLY_FLASH_SIZE
#define R       SLY_STM32_FLASH_REGS
#define WRP_END 0x4000u                 /* below this: write-protected in the option bytes */

typedef struct { uint32_t start, size, count; } grp_t;
static const grp_t groups[] = SLY_SECTOR_GROUPS;

static uint8_t flash[SIZE], cached[SIZE], written[SIZE / 8];
static uint8_t line_valid[SIZE / 32];
static uint32_t acr, cr, sr, ar, busy, keys;
static int violations, erases, programs, feeds;
static const char* why = "";

#if defined(SLY_STM32_FLASH_F0F1)
enum { KEYR = 0x04, SR = 0x0C, CR = 0x10, AR = 0x14, ACR = 0xFF };
#define LOCK    (1u << 7)
#define BSY     (1u << 0)
#define PG      (1u << 0)
#define ER      (1u << 1)
#define STRT    (1u << 6)
#define E_WRP   (1u << 4)
#define E_PROG  (1u << 2)
#elif defined(SLY_STM32_FLASH_F2F4)
enum { ACR = 0x00, KEYR = 0x04, SR = 0x0C, CR = 0x10, AR = 0xFF };
#define LOCK    (1u << 31)
#define BSY     (1u << 16)
#define PG      (1u << 0)
#define ER      (1u << 1)
#define STRT    (1u << 16)
#define E_WRP   (1u << 4)
#define E_PROG  (1u << 6)
#else
enum { ACR = 0x00, KEYR = 0x08, SR = 0x10, CR = 0x14, AR = 0xFF };
#define LOCK    (1u << 31)
#define BSY     (1u << 16)
#define PG      (1u << 0)
#define ER      (1u << 1)
#define STRT    (1u << 16)
#define E_WRP   (1u << 4)
#define E_PROG  (1u << 3)
static uint32_t half_at = 1, half;      /* the first word of a double-word, waiting for the second */
#define ECCR    0x18
#define ECC2R   0x1C                    /* G0B1: bank 2's */
#define ECCD    (1u << 31)
static uint8_t ecc_bad[SIZE / 8];       /* double-words whose ECC fails */
static uint32_t eccr;
static int nmis, nmis_unclaimed;
#endif

static void violate(const char* w) { violations++; why = w; fprintf(stderr, "  model: %s\n", w); }
void mcu_wdt_feed(void) { feeds++; }

static bool dcache_on(void) {
#ifdef SIM_L1
    return true;                        /* the core's: the app turned it on */
#elif defined(SIM_DCACHE)
    return acr & (1u << 10);
#else
    return false;
#endif
}

static void erase_range(uint32_t start, uint32_t size) {
    erases++;
#ifndef SIM_L1
    if (dcache_on()) violate("erase with the data cache on");
#endif
    if (start < WRP_END) { sr |= E_WRP; return; }
    memset(flash + start, 0xFF, size);
    memset(written + start / 8, 0, size / 8);
#ifdef ECCR
    memset(ecc_bad + start / 8, 0, size / 8);
#endif
    busy = 3;
}

static void start_erase(void) {
#if defined(SLY_STM32_FLASH_F0F1)
    uint32_t off = ar - BASE;
    if (ar < BASE || off >= SIZE) { violate("erase address outside the flash"); return; }
    erase_range(off - off % groups[0].size, groups[0].size);
#elif defined(SLY_STM32_FLASH_F2F4)
    uint32_t n = (cr >> 3) & 0x1F;
    if (((cr >> 8) & 3) != 2) violate("erase without x32 parallelism");
    for (unsigned g = 0; g < sizeof groups / sizeof groups[0]; g++) {
        if (n < groups[g].count) { erase_range(groups[g].start + n * groups[g].size, groups[g].size); return; }
        n -= groups[g].count;
    }
    violate("no such sector");
#else
    uint32_t page = (cr >> 3) & SIM_PNB_MASK, per_bank = SLY_STM32_BANK_PAGES ? SLY_STM32_BANK_PAGES : groups[0].count;
    bool bank2 = SLY_STM32_BKER_BIT && (cr >> SLY_STM32_BKER_BIT & 1);
    if (bank2) {
        if (page + 1 < SIM_BANK2_PAGE + 1) { violate("bank 2 has no page of that number"); return; }
        page -= SIM_BANK2_PAGE;
    }
    if (page >= per_bank) { violate("no such page"); return; }
    erase_range((page + (bank2 ? per_bank : 0)) * groups[0].size, groups[0].size);
#endif
}

static void put(uint32_t off, const void* v, unsigned n) {
    programs++;
    for (unsigned i = 0; i < n; i++) {
        flash[off + i] &= ((const uint8_t*)v)[i];
#ifndef SIM_L1
        cached[off + i] = flash[off + i];               /* the ST caches follow a write */
#endif
    }
    written[off / 8] = 1;
    busy = 2;
}

uint32_t sim_rd(uint32_t a, unsigned bits) {
    if (a - BASE < SIZE) {
        uint32_t off = a - BASE, v = 0;
        if (off % (bits / 8)) violate("unaligned read");
        if (dcache_on()) {
            uint32_t l = off / 32;
            if (!line_valid[l]) { memcpy(cached + l * 32, flash + l * 32, 32); line_valid[l] = 1; }
            memcpy(&v, cached + off, bits / 8);
        } else {
            memcpy(&v, flash + off, bits / 8);
        }
#ifdef ECCR
        if (ecc_bad[off / 8]) {                         /* the NMI, taken right after the read */
            eccr |= ECCD;
            nmis++;
            if (!mcu_flash_nmi()) nmis_unclaimed++;
        }
#endif
        return v;
    }
    if (a == 0xE000ED14u)                               /* CCR.DC */
#ifdef SIM_L1
        return 1u << 16;
#else
        return 0;
#endif
    switch (a - R) {
    case ACR: return acr;
    case CR: return cr;
#ifdef ECCR
    case ECCR: return eccr;
#if SLY_STM32_BANK2_PAGE
    case ECC2R: return 0;
#endif
#endif
    case SR: if (busy) { busy--; return sr | BSY; } return sr;
    }
    violate("read of an unexpected address");
    return 0;
}

static void write_flash(uint32_t off, uint32_t v, unsigned bits) {
    if (!(cr & PG) || (cr & (ER | LOCK))) { violate("flash written without PG"); return; }
#ifndef SIM_L1
    if (dcache_on()) violate("programming with the data cache on");
#endif
    if (busy) violate("flash written while busy");
    if (off < WRP_END) { sr |= E_WRP; return; }
#if defined(SLY_STM32_FLASH_F0F1)
    uint16_t h = (uint16_t)v, old;
    if (bits != 16) { violate("not a half-word"); return; }
    memcpy(&old, flash + off, 2);
    if (old != 0xFFFF && h) { sr |= E_PROG; return; }   /* PGERR */
    put(off, &h, 2);
#elif defined(SLY_STM32_FLASH_F2F4)
    if (bits != 32 || ((cr >> 8) & 3) != 2) { violate("not a word at x32"); return; }
    put(off, &v, 4);
#else
    if (bits != 32) { violate("not a word"); return; }
    if (off % 8 == 0) { half = v; half_at = off; return; }
    if (half_at != off - 4) { violate("second word of a double-word without the first"); return; }
    half_at = 1;
    if (written[off / 8]) { sr |= E_PROG; return; }     /* PROGERR */
    uint32_t dw[2] = { half, v };
    put(off - 4, dw, 8);
#endif
}

void sim_wr(uint32_t a, uint32_t v, unsigned bits) {
    if (a - BASE < SIZE) { write_flash(a - BASE, v, bits); return; }
    if (a == 0xE000EF5Cu) {                             /* DCIMVAC */
        if (v - BASE < SIZE) line_valid[(v - BASE) / 32] = 0;
        return;
    }
    uint32_t reg = a - R;
    if (bits != 32) violate("register written with a narrow access");
    if (reg == ACR) {
#if defined(SIM_DCACHE)
        if ((v & (1u << 12)) && (v & (1u << 10))) violate("data cache reset while on");
        if (v & (1u << 12)) memset(line_valid, 0, sizeof line_valid);
#else
        if ((v ^ acr) & ((1u << 10) | (1u << 12))) violate("no data cache on this part");
#endif
        if ((v & (1u << 11)) && (v & (1u << 9))) violate("instruction cache reset while on");
        acr = v;
        return;
    }
    if (busy) violate("register written while busy");
    if (reg == KEYR) {
        if (v == (keys == 0 ? 0x45670123u : 0xCDEF89ABu)) keys++;
        else violate("wrong key");
        if (keys == 2) { cr &= ~LOCK; keys = 0; }
    } else if (reg == SR) {
        sr &= ~v;
#ifdef ECCR
    } else if (reg == ECCR) {
        eccr &= ~(v & (3u << 30));                      /* ECCD, ECCC: write 1 to clear */
#endif
    } else if (reg == AR) {
        ar = v;
    } else if (reg == CR) {
        if (cr & LOCK) { violate("FLASH_CR written while locked"); return; }
        cr = v & ~STRT;
        if (v & STRT) { if (v & ER) start_erase(); else violate("start without an erase selected"); }
    } else {
        violate("write to an unexpected address");
    }
}

/* ------------------------------------------------------------------------------------- */
static int checks, fails;
#define CHECK(c, what) do { checks++; if (!(c)) { fails++; printf("  FAIL %s (line %d)\n", what, __LINE__); } } while (0)

static bool all(uint32_t off, uint32_t n, uint8_t v) {
    for (uint32_t i = 0; i < n; i++) if (flash[off + i] != v) return false;
    return true;
}
static void fill(uint8_t* b, uint32_t n, uint32_t seed) {
    for (uint32_t i = 0; i < n; i++) b[i] = (uint8_t)(seed * 131u + i * 7u + (i >> 5));
}
/* what the CPU sees, caches and all */
static bool seen(uint32_t off, uint32_t n, uint8_t v) {
    for (uint32_t i = 0; i < n; i++) if ((uint8_t)sim_rd(BASE + off + i, 8) != v) return false;
    return true;
}
#ifdef ECCR
static bool all_zero(const uint8_t* b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (b[i]) return false;
    return true;
}
#endif
/* an app or an earlier check read this: it is in the caches now */
static void warm(uint32_t off, uint32_t n) { for (uint32_t i = 0; i < n; i += 4) (void)sim_rd(BASE + off + i, 32); }

int main(void) {
    const uint32_t acr0 = SIM_ACR;
    uint8_t buf[1024], page[256];
    acr = acr0;
    cr = LOCK;
    memset(flash, 0x00, sizeof flash);
    memset(written, 1, sizeof written);

    /* every erase unit in turn: that one goes blank, and nothing else does */
    bool only_that = true, right = true;
    for (unsigned g = 0; g < sizeof groups / sizeof groups[0]; g++)
        for (uint32_t k = 0; k < groups[g].count; k++) {
            uint32_t s = groups[g].start + k * groups[g].size, n = groups[g].size;
            if (s < WRP_END) continue;
            warm(s, n);
            right &= mcu_flash_erase(s, 1) == SLY_OK && all(s, n, 0xFF) && seen(s, n, 0xFF);
            only_that &= all(s - 4, 4, 0x00) && (s + n == SIZE || all(s + n, 4, 0x00)) && all(WRP_END, 4, s == WRP_END ? 0xFF : 0x00);
            memset(flash + s, 0x00, n);
            memset(written + s / 8, 1, n / 8);
            memset(line_valid, 0, sizeof line_valid);
        }
    CHECK(right, "each unit: erased, and seen blank through the caches");
    CHECK(only_that, "each unit: nothing else touched");
    CHECK(feeds > 0, "watchdog fed");

    /* the top of the flash, where updates go on a dual-bank part */
    const grp_t* top = &groups[sizeof groups / sizeof groups[0] - 1];
    const uint32_t N = top->size < 2048 ? 2048 : top->size, S = SIZE - N;
    warm(S, 2048);
    CHECK(mcu_flash_erase(S, N) == SLY_OK, "erase the last unit");
    warm(S, 2048);                                      /* blank, and cached as blank */
    fill(buf, sizeof buf, 1);
    CHECK(mcu_flash_program(S, buf, sizeof buf) == SLY_OK, "program 1 KB");
    bool same = true;
    for (uint32_t i = 0; i < sizeof buf; i++) same &= flash[S + i] == buf[i] && (uint8_t)sim_rd(BASE + S + i, 8) == buf[i];
    CHECK(same, "it landed, and reads back");
    int before = programs;
    CHECK(mcu_flash_program(S, buf, sizeof buf) == SLY_OK && programs == before, "the same again: nothing to do");

    /* the core pads its pages with 0xFF and fills the rest in later */
    memset(page, 0xFF, sizeof page);
    fill(page, 64, 2);
    CHECK(mcu_flash_program(S + 1024, page, 256) == SLY_OK, "a padded page");
    memset(page, 0xFF, 64);
    fill(page + 64, 192, 3);
    CHECK(mcu_flash_program(S + 1024, page, 256) == SLY_OK && !memcmp(flash + S + 1024 + 64, page + 64, 192), "the rest of it");

    /* data already there */
    fill(page, 8, 4);
    memcpy(buf, flash + S, 8);
#if defined(SLY_STM32_FLASH_F2F4)
    (void)mcu_flash_program(S, page, 8);                /* this one just clears bits, and says so if that isn't the value */
#else
    CHECK(mcu_flash_program(S, page, 8) == SLY_E_IO && !memcmp(flash + S, buf, 8), "over data: refused, unchanged");
#endif

    /* error flags left by whoever used the controller last (an L4 can even start with OPTVERR set) */
    memset(page, 0x5A, 8);
    sr = E_PROG;
    CHECK(mcu_flash_program(S + 1536, page, 8) == SLY_OK && all(S + 1536, 8, 0x5A), "old error flags don't fail a new write");
    sr = E_PROG;
    CHECK(mcu_flash_erase(S, N) == SLY_OK && all(S, N, 0xFF), "... or an erase");

    /* write protection: an error, not silence */
    CHECK(mcu_flash_erase(0, 1) == SLY_E_IO, "erase of a protected unit");
    memset(flash, 0xFF, 64);
    memset(written, 0, 8);
    memset(line_valid, 0, sizeof line_valid);
    CHECK(mcu_flash_program(0, page, 8) == SLY_E_IO, "write to a protected unit");

    /* arguments */
    CHECK(mcu_flash_program(S + 1, page, 8) == SLY_E_BADARG && mcu_flash_program(S, page, 1) == SLY_E_BADARG, "alignment");
    CHECK(mcu_flash_erase(SIZE, 1) == SLY_E_BADARG && mcu_flash_program(SIZE - 8, buf, 16) == SLY_E_BADARG, "past the end");

#ifdef ECCR
    /* ECC: a torn double-word in the middle of 64 bytes */
    CHECK(mcu_flash_erase(S, N) == SLY_OK, "ECC: erase");
    fill(page, 64, 5);
    CHECK(mcu_flash_program(S, page, 64) == SLY_OK, "ECC: 64 bytes");
    ecc_bad[(S + 24) / 8] = 1;
    flash[S + 26] ^= 0x10;                              /* (what is really there: nobody knows) */
    uint8_t got[64], want[64];
    memcpy(want, page, 64);
    memset(want + 24, 0, 8);
    nmis = nmis_unclaimed = 0;
    CHECK(mcu_flash_read(S, got, 64) == SLY_OK && !memcmp(got, want, 64), "ECC: read: the torn unit reads as zeros, the rest as written");
    CHECK(mcu_flash_read(S + 27, got, 9) == SLY_OK && !memcmp(got, want + 27, 9), "ECC: and a read that starts inside it");
    CHECK(nmis > 0 && nmis_unclaimed == 0 && !(eccr & ECCD), "ECC: every NMI the driver's, ECCD cleared");
    CHECK(mcu_flash_read(S + 32, got, 32) == SLY_OK && !memcmp(got, page + 32, 32), "ECC: a clean read");
    memset(page + 64, 0x3C, 8);
    CHECK(mcu_flash_program(S + 16, page + 16, 16) == SLY_E_IO, "ECC: writing over it: refused");
    memset(got, 0xFF, 16);
    CHECK(mcu_flash_program(S + 16, got, 16) == SLY_OK, "ECC: ones over it: nothing to do");
    CHECK(mcu_flash_program(S + 64, page + 64, 8) == SLY_OK && flash[S + 64] == 0x3C, "ECC: the unit after it: written");
    CHECK(nmis_unclaimed == 0, "ECC: no NMI left to the fault handler");
    eccr |= ECCD;
    CHECK(!mcu_flash_nmi(), "ECC: an NMI outside a read is the fault handler's");
    eccr = 0;
    memset(ecc_bad + S / 8, 1, N / 8);                  /* a page half erased */
    CHECK(mcu_flash_read(S, got, 64) == SLY_OK && all_zero(got, 64), "ECC: a torn erase reads as zeros");
    CHECK(mcu_flash_erase(S, N) == SLY_OK && seen(S, 64, 0xFF) && nmis_unclaimed == 0, "ECC: and erases again, checked blank");
#endif

    /* left as found */
    CHECK((cr & LOCK) && !(cr & (PG | ER)), "locked again");
    CHECK(acr == acr0, "caches as they were");
    CHECK(violations == 0, why);
    printf("%s flash model: %d checks, %d failed\n", SIM_NAME, checks, fails);
    return fails != 0;
}
