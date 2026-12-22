/*
 * MimiBoot-Mu - STM32 internal flash, three controller families
 *
 *   F0F1    F0, F1, F3: pages, half-word programming; a half-word that isn't
 *           blank can only be written to 0x0000
 *   F2F4    F2, F4, F7: sectors of mixed sizes, word programming (x32: 2.7-3.6 V)
 *   L4G0G4  L4, G0, G4: pages, double-word programming with ECC; a double-word
 *           can be programmed once per erase
 *
 * Every erase is checked blank afterwards and every program is read back, so
 * a controller that silently does nothing (QEMU has no flash interface) or
 * a write that didn't take reports SLY_E_IO instead of corrupting the log.
 * Units whose new value is all ones are skipped ("0xFF programs nothing"):
 * that keeps ECC parts writable in the core's page-padded writes.
 *
 * ECC (L4, G0, G4): a double-word a power cut caught half written, or a page
 * half erased, fails its ECC, and reading it raises an NMI. The fault handler
 * resets, and the log and config are read before anything else at the next
 * boot: the board would reset forever. So the bootloader reads the flash
 * through mcu_flash_read(): while it reads, the NMI is the driver's
 * (mcu_flash_nmi() clears ECCD), and a unit that failed reads as zeros. Zeros
 * are never blank, so never written again (ECC flash can't anyway), and never
 * a valid record or image: the same as a torn unit on flash without ECC.
 *
 * The caches in front of the flash (F2, F4, L4, G4; the G0 has the instruction
 * one) don't notice an erase, and on F4, L4 and G4 the data cache can be
 * corrupted by a read while the flash is being written (errata "Data cache
 * might be corrupted during Flash memory read-while-write operation"). So the
 * data cache is off from unlock() to lock(), and both are emptied before they
 * go back on. L4 and G4 come out of reset with them on; elsewhere an app may
 * have turned them on. An F7 app may also have the core's own data cache on:
 * its lines are dropped before anything is read back.
 *
 * Every access goes through RD/WR so tests/sim_stm32.c can run the driver on
 * the host against a model of the three controllers.
 */
#include "sly/kernel.h"
#include "soc/st/stm32/stm32.h"
#include <string.h>

#ifdef SLY_HOST_SIM
#define BARRIER()       ((void)0)
#else
#define BARRIER()       __asm volatile("dsb\n isb" ::: "memory")
#endif

#define F SLY_STM32_FLASH_REGS
#define WAIT_LIMIT 20000000u

typedef struct { uint32_t start, size, count; } grp_t;
static const grp_t groups[] = SLY_SECTOR_GROUPS;

static bool sector_at(uint32_t off, uint32_t* idx, uint32_t* start, uint32_t* size) {
    uint32_t base_idx = 0;
    for (unsigned g = 0; g < sizeof groups / sizeof groups[0]; g++) {
        const grp_t* s = &groups[g];
        if (off >= s->start && off - s->start < s->size * s->count) {
            uint32_t k = (off - s->start) / s->size;
            *idx = base_idx + k;
            *start = s->start + k * s->size;
            *size = s->size;
            return true;
        }
        base_idx += s->count;
    }
    return false;
}

#if defined(SLY_STM32_FLASH_F0F1)
/* FLASH: KEYR 0x04, SR 0x0C, CR 0x10, AR 0x14 */
#define KEYR    (F + 0x04)
#define SR      (F + 0x0C)
#define CR      (F + 0x10)
#define AR      (F + 0x14)
#define SR_BSY  (1u << 0)
#define SR_ERR  ((1u << 2) | (1u << 4))     /* PGERR, WRPRTERR */
#define SR_EOP  (1u << 5)
#define CR_PG   (1u << 0)
#define CR_PER  (1u << 1)
#define CR_STRT (1u << 6)
#define CR_LOCK (1u << 7)
#define UNIT    2u
#elif defined(SLY_STM32_FLASH_F2F4)
/* FLASH: KEYR 0x04, SR 0x0C, CR 0x10 */
#define KEYR    (F + 0x04)
#define SR      (F + 0x0C)
#define CR      (F + 0x10)
#define SR_BSY  (1u << 16)
#define SR_ERR  ((1u << 1) | (0xFu << 4))   /* OPERR, WRPERR, PGAERR, PGPERR, PGSERR */
#define SR_EOP  (1u << 0)
#define CR_PG   (1u << 0)
#define CR_SER  (1u << 1)
#define CR_SNB  (0x1Fu << 3)
#define CR_PSIZE (3u << 8)
#define CR_X32  (2u << 8)
#define CR_STRT (1u << 16)
#define CR_LOCK (1u << 31)
#define UNIT    4u
#define HAS_CACHES 1
#ifndef SLY_STM32_SNB_GAP_AT                 /* 2 MB dual-bank F42x/F43x: bank 2 sectors start at SNB 16 */
#define SLY_STM32_SNB_GAP_AT 0
#endif
#elif defined(SLY_STM32_FLASH_L4G0G4)
/* FLASH: KEYR 0x08, SR 0x10, CR 0x14 */
#define KEYR    (F + 0x08)
#define SR      (F + 0x10)
#define CR      (F + 0x14)
#define SR_BUSY ((1u << 16) | (1u << 18))   /* BSY(1), CFGBSY (G0; reserved-0 elsewhere) */
#define SR_BSY  SR_BUSY
#define SR_ERR  0xC3FAu                     /* OPERR..FASTERR, RDERR, OPTVERR */
#define SR_EOP  (1u << 0)
#define CR_PG   (1u << 0)
#define CR_PER  (1u << 1)
#define CR_PNB  (0x3FFu << 3)
#define CR_STRT (1u << 16)
#define CR_LOCK (1u << 31)
#define UNIT    8u
#define HAS_CACHES 1
#ifndef SLY_STM32_BANK2_PAGE                 /* what bank 2's first page is called: 0, or 256 on the G0B1 */
#define SLY_STM32_BANK2_PAGE 0
#endif
#else
#error "no STM32 flash family selected"
#endif

static int wait_idle(void) {
    for (uint32_t n = 0; RD32(SR) & SR_BSY; n++)
        if (n > WAIT_LIMIT) return SLY_E_TIMEOUT;
    uint32_t sr = RD32(SR);
    WR32(SR, sr & (SR_ERR | SR_EOP));     // write-1-to-clear
    return (sr & SR_ERR) ? SLY_E_IO : SLY_OK;
}

/* An error flag a previous user left set isn't ours, and blocks programming on some parts (an L4 can
 * come out of reset with OPTVERR set): cleared here, only a controller that stays busy is an error */
static int unlock(void) {
    int rc = wait_idle();
    if (RD32(CR) & CR_LOCK) {
        WR32(KEYR, 0x45670123u);
        WR32(KEYR, 0xCDEF89ABu);
    }
    return rc == SLY_E_TIMEOUT ? rc : SLY_OK;
}
static void lock(void) { WR32(CR, RD32(CR) | (CR_LOCK)); }

#ifdef HAS_CACHES
#define ACR     (F + 0x00)
#define ACR_ICEN  (1u << 9)                 /* (F7: the ART accelerator, same rules) */
#define ACR_DCEN  (1u << 10)                /* (G0, F7: reserved, 0) */
#define ACR_ICRST (1u << 11)
#define ACR_DCRST (1u << 12)
static uint32_t acr_was;

static void caches_off(void) {
    acr_was = RD32(ACR);
    if (acr_was & ACR_DCEN) WR32(ACR, acr_was & ~ACR_DCEN);
}
static void caches_back(void) {
    uint32_t off = acr_was & ~(ACR_ICEN | ACR_DCEN);
    uint32_t rst = (acr_was & ACR_ICEN ? ACR_ICRST : 0) | (acr_was & ACR_DCEN ? ACR_DCRST : 0);
    if (!rst) return;
    WR32(ACR, off);                       // a cache can only be reset while it is off
    WR32(ACR, off | rst);
    WR32(ACR, off);
    WR32(ACR, acr_was);
}
#else
static void caches_off(void) {}
static void caches_back(void) {}
#endif

/* the core's own data cache (Cortex-M7; the enable bit reads 0 on the others): forget [addr, addr+len) */
static void refetch(uint32_t addr, uint32_t len) {
#if defined(SLY_STM32_FLASH_F2F4)
    if (!(RD32(0xE000ED14u) & (1u << 16))) return;     // CCR.DC
    BARRIER();
    for (uint32_t a = addr & ~31u; a < addr + len; a += 32) WR32(0xE000EF5Cu, a);   // DCIMVAC
    BARRIER();
#else
    (void)addr; (void)len;
#endif
}

/* [addr, addr + n) into out: through volatile half-word reads (the driver's
 * own checks), or memcpy (the bootloader's reads: images are hashed through it) */
static void copy(uint8_t* out, uint32_t addr, size_t n, bool fast) {
#ifndef SLY_HOST_SIM
    if (fast) { memcpy(out, (const void*)(uintptr_t)addr, n); return; }
#else
    (void)fast;
#endif
    for (size_t i = 0; i < n; i++)
        out[i] = (uint8_t)(RD16((addr + (uint32_t)i) & ~1u) >> (((addr + (uint32_t)i) & 1u) * 8));
}

#if defined(SLY_STM32_FLASH_L4G0G4)
#define ECCR      (F + 0x18)
#define ECCR_ECCD (1u << 31)                /* write 1 to clear (ECCC too; ECCIE is kept) */
#if SLY_STM32_BANK2_PAGE
#define ECC2R     (F + 0x1C)                /* G0B1/G0C1: bank 2 has its own */
#endif
static volatile bool ecc_reading, ecc_failed;

bool mcu_flash_nmi(void) {
    if (!ecc_reading) return false;         // not during a read of ours: the fault handler's
    bool ours = false;
    uint32_t e = RD32(ECCR);
    if (e & ECCR_ECCD) { WR32(ECCR, e); ours = true; }
#ifdef ECC2R
    e = RD32(ECC2R);
    if (e & ECCR_ECCD) { WR32(ECC2R, e); ours = true; }
#endif
    if (ours) ecc_failed = true;
    return ours;
}

/* false if a unit failed its ECC: those read as zeros */
static bool read_units(uint8_t* out, uint32_t addr, size_t n, bool fast) {
    ecc_failed = false;
    ecc_reading = true;
    copy(out, addr, n, fast);
    BARRIER();                              // an NMI the reads raised is taken before the check
    bool clean = !ecc_failed;
    for (uint32_t a = addr; !clean && a < addr + n;) {     // again by units: which ones
        uint32_t end = (a & ~7u) + 8 < addr + n ? (a & ~7u) + 8 : addr + (uint32_t)n;
        ecc_failed = false;
        copy(out + (a - addr), a, end - a, false);
        BARRIER();
        if (ecc_failed) memset(out + (a - addr), 0, end - a);
        a = end;
    }
    ecc_reading = false;
    return clean;
}

int mcu_flash_read(uint32_t off, void* buf, size_t len) {
    if (off > SLY_FLASH_SIZE || len > SLY_FLASH_SIZE - off) return SLY_E_BADARG;
    read_units(buf, SLY_FLASH_BASE + off, len, true);
    return SLY_OK;
}

static bool blank(uint32_t addr, uint32_t len) {
    static const uint8_t ones[32] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    for (uint32_t i = 0; i < len; i += 32) {
        uint8_t b[32];
        if (!read_units(b, addr + i, 32, false) || memcmp(b, ones, 32)) return false;
    }
    return true;
}
#else
static bool read_units(uint8_t* out, uint32_t addr, size_t n, bool fast) {
    copy(out, addr, n, fast);
    return true;
}

static bool blank(uint32_t addr, uint32_t len) {
    for (uint32_t i = 0; i < len; i += 4)
        if (RD32(addr + i) != 0xFFFFFFFFu) return false;
    return true;
}
#endif

static void fetch(uint32_t addr, uint8_t out[8]) { read_units(out, addr, UNIT, false); }

static int erase_one(uint32_t idx, uint32_t start) {
    int rc;
#if defined(SLY_STM32_FLASH_F0F1)
    (void)idx;
    WR32(CR, RD32(CR) | (CR_PER));
    WR32(AR, SLY_FLASH_BASE + start);
    WR32(CR, RD32(CR) | (CR_STRT));
    rc = wait_idle();
    WR32(CR, RD32(CR) & (~CR_PER));
#elif defined(SLY_STM32_FLASH_F2F4)
    (void)start;
    uint32_t snb = idx;
#if SLY_STM32_SNB_GAP_AT
    if (snb >= SLY_STM32_SNB_GAP_AT) snb += 4;
#endif
    WR32(CR, (RD32(CR) & ~(CR_SNB | CR_PSIZE)) | CR_SER | (snb << 3) | CR_X32);
    WR32(CR, RD32(CR) | (CR_STRT));
    rc = wait_idle();
    WR32(CR, RD32(CR) & (~(CR_SER | CR_SNB)));
#else
    (void)start;
    uint32_t page = idx, bker = 0;
#if SLY_STM32_BANK_PAGES
    if (page >= SLY_STM32_BANK_PAGES) { page = page - SLY_STM32_BANK_PAGES + SLY_STM32_BANK2_PAGE; bker = 1; }
#endif
    uint32_t bk = SLY_STM32_BKER_BIT ? (1u << SLY_STM32_BKER_BIT) : 0;
    WR32(CR, (RD32(CR) & ~(CR_PNB | bk)) | CR_PER | (page << 3) | (bker ? bk : 0));
    WR32(CR, RD32(CR) | (CR_STRT));
    rc = wait_idle();
    WR32(CR, RD32(CR) & (~(CR_PER | CR_PNB | bk)));
#endif
    return rc;
}

int mcu_flash_erase(uint32_t off, size_t len) {
    if (off >= SLY_FLASH_SIZE || len > SLY_FLASH_SIZE - off) return SLY_E_BADARG;
    uint32_t end = off + (uint32_t)len;
    caches_off();
    int rc = unlock();
    while (rc == SLY_OK && off < end) {
        uint32_t idx, start, size;
        if (!sector_at(off, &idx, &start, &size)) { rc = SLY_E_BADARG; break; }
#ifndef SLY_CM_CLIENT
        mcu_wdt_feed();                     // big F2/F4/F7 sectors take seconds each
#endif
        rc = erase_one(idx, start);
        refetch(SLY_FLASH_BASE + start, size);
        if (rc == SLY_OK && !blank(SLY_FLASH_BASE + start, size)) rc = SLY_E_IO;
        off = start + size;
    }
    lock();
    caches_back();
    return rc;
}

int mcu_flash_program(uint32_t off, const void* buf, size_t len) {
    if (off >= SLY_FLASH_SIZE || len > SLY_FLASH_SIZE - off || (off % UNIT) || (len % UNIT)) return SLY_E_BADARG;
    const uint8_t* src = buf;
    caches_off();
    int rc = unlock();
    refetch(SLY_FLASH_BASE + off, (uint32_t)len);
    for (uint32_t i = 0; rc == SLY_OK && i < len; i += UNIT) {
        uint32_t addr = SLY_FLASH_BASE + off + i;
        uint8_t want[8], old[8], ones[8];
        memcpy(want, src + i, UNIT);
        fetch(addr, old);
        memset(ones, 0xFF, sizeof ones);
        if (!memcmp(want, ones, UNIT)) continue;        // programs nothing
        if (!memcmp(old, want, UNIT)) continue;         // already holds it
#if defined(SLY_STM32_FLASH_L4G0G4)
        if (memcmp(old, ones, UNIT)) { rc = SLY_E_IO; break; }   // ECC: one write per erase
#endif
        if ((rc = wait_idle()) != SLY_OK) break;
        WR32(CR, RD32(CR) | (CR_PG));
#if defined(SLY_STM32_FLASH_F0F1)
        uint16_t hw;
        memcpy(&hw, want, 2);
        WR16(addr, hw);
#elif defined(SLY_STM32_FLASH_F2F4)
        WR32(CR, (RD32(CR) & ~CR_PSIZE) | CR_X32 | CR_PG);
        uint32_t w;
        memcpy(&w, want, 4);
        WR32(addr, w);
#else
        uint32_t w0, w1;
        memcpy(&w0, want, 4);
        memcpy(&w1, want + 4, 4);
        WR32(addr, w0);
        BARRIER();
        WR32(addr + 4, w1);
#endif
        BARRIER();
        rc = wait_idle();
        WR32(CR, RD32(CR) & (~CR_PG));
        // read back: NOR semantics, bits only go 1 -> 0
        uint8_t got[8];
        refetch(addr, UNIT);
        fetch(addr, got);
        for (unsigned k = 0; rc == SLY_OK && k < UNIT; k++)
            if (got[k] != (uint8_t)(old[k] & want[k])) rc = SLY_E_IO;
    }
    lock();
    caches_back();
    return rc;
}
