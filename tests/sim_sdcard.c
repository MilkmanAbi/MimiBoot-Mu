/*
 * Host test: drivers/block/sd-spi.c over drivers/spi/gpio-spi.c, down to the wires,
 * against a model of an SD card in SPI mode: SDSC v1, SDSC v2 and SDHC, one that is
 * slow, one that isn't an SD card, a missing one, wrong checksums, and one pulled
 * out in the middle. The card is strict: 74 clocks before CMD0, CRC7 on every
 * command, 512-byte blocks only once it was told so, and nothing but CMD0 before
 * it is in SPI mode. tests/test_sim_flash.py builds it for the vendors' GPIO blocks.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sly/block.h"
#include "sly/kernel.h"
#include "sly/spi-nor.h"

enum { NONE, SDSC1, SDSC2, SDHC, MMC };
static struct {
    int kind;
    bool spi, up, app, crc, block512;
    int busy;                                   /* ACMD41 answers "not yet" this often */
    int latency;                                /* bytes before a data token */
    int bad_crc;                                /* this many blocks go out with a wrong checksum */
    int out_after;                              /* pulled out after this many data blocks (-1: never) */
    uint8_t cmd[6], q[600];                     /* the command coming in, the answer going out */
    int ncmd, qn, qi;
} c;
static int commands, bad_commands, blocks;
static uint8_t dev_out;

static uint8_t pattern(uint32_t lba, int i) { return (uint8_t)(lba * 37u + (uint32_t)i * 11u + (lba >> 8)); }

static uint8_t crc7(const uint8_t* d, int n) {      /* written from the polynomial, not from the driver */
    unsigned r = 0;
    for (int i = 0; i < n * 8; i++) {
        unsigned bit = (d[i / 8] >> (7 - i % 8)) & 1, top = (r >> 6) & 1;
        r = (r << 1) & 0x7F;
        if (bit ^ top) r ^= 0x09;
    }
    return (uint8_t)(r << 1 | 1);
}
static uint16_t crc16(const uint8_t* d, int n) {
    unsigned r = 0;
    for (int i = 0; i < n * 8; i++) {
        unsigned bit = (d[i / 8] >> (7 - i % 8)) & 1, top = (r >> 15) & 1;
        r = (r << 1) & 0xFFFF;
        if (bit ^ top) r ^= 0x1021;
    }
    return (uint16_t)r;
}

static bool dev_there(void) { return c.kind != NONE; }
static void dev_select(void) { c.ncmd = c.qn = c.qi = 0; }
static void dev_end(bool whole) { if (!whole) bad_commands++; }
static uint32_t clocks_at_start(void);

static void say(uint8_t b) { c.q[c.qn++] = b; }

static void run_command(void) {
    uint8_t n = c.cmd[0] & 0x3F;
    uint32_t arg = (uint32_t)c.cmd[1] << 24 | (uint32_t)c.cmd[2] << 16 | (uint32_t)c.cmd[3] << 8 | c.cmd[4];
    bool app = c.app, crc_ok = c.cmd[5] == crc7(c.cmd, 5);
    c.app = false;
    c.qn = c.qi = 0;
    commands++;
    if (!c.spi && n != 0) { bad_commands++; return; }           /* still on its own bus: no answer */
    if (n == 0 && clocks_at_start() < 74) { bad_commands++; return; }
    say(0xFF);                                                  /* NCR */
    uint8_t idle = c.up ? 0 : 1;
    if ((c.crc || n == 0 || n == 8) && !crc_ok) { bad_commands++; say(0x08 | idle); return; }
    if (n == 0) { c.spi = true; c.up = c.crc = c.block512 = false; say(0x01); }
    else if (n == 8) {
        if (c.kind != SDSC2 && c.kind != SDHC) { say(0x05); return; }
        say(idle); say(0); say(0); say((uint8_t)(arg >> 8)); say((uint8_t)arg);
    } else if (n == 59) { c.crc = arg & 1; say(idle); }
    else if (n == 55) { if (c.kind == MMC) say(0x05); else { c.app = true; say(idle); } }
    else if (n == 41 && app) {
        if (c.kind == SDHC && !(arg & 0x40000000u)) { say(1); return; }        /* a big card waits for a host that can */
        if (c.busy) c.busy--; else c.up = true;
        say(c.up ? 0 : 1);
    } else if (n == 58) { say(idle); say(c.kind == SDHC ? 0xC0 : 0x80); say(0xFF); say(0x80); say(0); }
    else if (n == 16) { c.block512 = arg == 512; say(c.block512 ? 0 : 0x40); }
    else if (n == 17) {
        uint32_t lba = c.kind == SDHC ? arg : arg / 512;
        if (!c.up || (c.kind != SDHC && (!c.block512 || arg % 512))) { bad_commands++; say(0x40); return; }
        if (lba >= 1000000) { say(0x40); return; }
        say(0);
        for (int i = 0; i < c.latency; i++) say(0xFF);
        say(0xFE);
        int at = c.qn;
        for (int i = 0; i < 512; i++) say(pattern(lba, i));
        uint16_t k = crc16(c.q + at, 512);
        if (c.bad_crc) { c.bad_crc--; k ^= 0x40; }
        say((uint8_t)(k >> 8));
        say((uint8_t)k);
        blocks++;
        if (c.out_after >= 0 && blocks > c.out_after) c.qn -= 300;             /* the rest never comes */
    } else say(0x04 | idle);
}

static void dev_byte(uint8_t b) {
    dev_out = 0xFF;
    if (c.kind == NONE) return;
    if (c.qi < c.qn) { dev_out = c.q[c.qi++]; if (c.out_after >= 0 && blocks > c.out_after && c.qi == c.qn) c.kind = NONE; return; }
    if (!c.ncmd && (b & 0xC0) != 0x40) return;
    c.cmd[c.ncmd++] = b;
    if (c.ncmd == 6) { run_command(); c.ncmd = 0; if (c.qi < c.qn) dev_out = c.q[c.qi++]; }
}

#define SIM_PORT(w) SLY_CARD_##w##_PORT
#define SIM_PIN(w)  SLY_CARD_##w##_PIN
#include "tests/sim_gpio.h"
static uint32_t clocks_at_start(void) { return bus.clocks_high; }

static int checks, fails;
#define CHECK(x, what) do { checks++; if (!(x)) { fails++; printf("  FAIL %s (line %d)\n", what, __LINE__); } } while (0)
static const sly_block_t card = SLY_SD_CARD("sd", &sly_card_spi);

static void insert(int kind) { memset(&c, 0, sizeof c); c.kind = kind; c.out_after = -1; c.latency = 3; c.busy = 5; bus.clocks_high = 0; blocks = 0; }
static bool reads(uint32_t lba) {
    uint8_t b[512];
    memset(b, 0, sizeof b);
    if (card.read(&card, lba, b) != SLY_OK) return false;
    for (int i = 0; i < 512; i++) if (b[i] != pattern(lba, i)) return false;
    return true;
}

int main(void) {
    uint8_t b[512];
    insert(NONE);
    CHECK(card.open(&card) == SLY_E_TIMEOUT, "no card: said so");
    CHECK(commands == 0, "and nothing answered");

    static const struct { int kind; const char* what; } kinds[] = { { SDHC, "SDHC" }, { SDSC2, "SDSC, version 2" }, { SDSC1, "SDSC, version 1" } };
    for (unsigned k = 0; k < 3; k++) {
        insert(kinds[k].kind);
        CHECK(card.open(&card) == SLY_OK, kinds[k].what);
        CHECK(reads(0) && reads(1) && reads(77777), "... reads the right blocks");
        CHECK(c.crc, "... with checksums on");
        CHECK(card.read(&card, 5000000, b) != SLY_OK, "... past its end: an error");
        CHECK(reads(2), "... and works after that");
    }
    CHECK(card.read(&card, 0x00800000u, b) == SLY_E_BADARG, "a block a byte-addressed card can't have");

    insert(SDHC);
    c.busy = 900;
    c.latency = 60;
    CHECK(card.open(&card) == SLY_OK && reads(9), "a slow one is waited for");
    c.bad_crc = 2;
    CHECK(reads(10) && blocks >= 4, "wrong checksums: asked again");
    c.bad_crc = 9;
    CHECK(card.read(&card, 11, b) == SLY_E_IO, "always wrong: an error, not bad data");

    insert(MMC);
    CHECK(card.open(&card) == SLY_E_UNSUPP, "an MMC card: not one of ours");

    insert(SDHC);
    CHECK(card.open(&card) == SLY_OK && reads(1), "in");
    c.out_after = blocks;
    CHECK(card.read(&card, 2, b) == SLY_E_IO, "pulled out in the middle of a block: an error");
    CHECK(card.open(&card) == SLY_E_TIMEOUT, "and gone");
    insert(SDHC);
    CHECK(card.open(&card) == SLY_OK && reads(3), "back in: starts over");

    card.close(&card);
    bool loose = true;
    for (int p = 0; p < N; p++) for (int i = 0; i < 32; i++) loose &= !output[p][i];
    CHECK(loose, "every pin released");
    CHECK(!bad_commands, "74 clocks first, right checksums, nothing out of order");
    CHECK(!violations, "GPIO registers used as they are");
    printf("SD card on %s pins: %d checks, %d failed\n", NAME, checks, fails);
    return fails != 0;
}
