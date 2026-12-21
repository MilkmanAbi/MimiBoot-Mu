/*
 * MimiBoot-Mu - SD cards over SPI: reading blocks
 *
 * SD, SDHC and SDXC (the simplified physical layer specification's SPI mode), not
 * old MMC cards. Checksums are on, both ways, and a block that comes in wrong is
 * asked for again.
 *
 * Going into SPI mode is one-way for a card: only taking its power away brings
 * it back to the 4-bit bus. An app that uses the SD peripheral instead of SPI
 * can't use a card this driver has talked to until the power has been off.
 */
#include "sly/block.h"
#include "sly/kernel.h"
#include "sly/spi-nor.h"

#define TRIES       3
#define WAIT_BYTES  100000u         /* for a card's slowest answers (250 ms by the spec): seconds, on any bus here */

static bool by_block;               /* SDHC / SDXC: addresses count blocks; older cards: bytes */

static void feed(uint32_t n) {
#if !defined(SLY_HOST_SIM)
    extern void mcu_wdt_feed(void);
    if (n % 512 == 0) mcu_wdt_feed();
#else
    (void)n;
#endif
}

static uint8_t in(const sly_spi_t* s) { uint8_t b; s->xfer(NULL, &b, 1); return b; }

static uint8_t crc7(const uint8_t* d, int n) {
    uint8_t c = 0;
    for (; n; n--, d++)
        for (int b = 7; b >= 0; b--) c = (uint8_t)(c << 1 ^ ((c >> 6 ^ *d >> b) & 1 ? 0x09 : 0));
    return (uint8_t)(c << 1 | 1);
}

static uint16_t crc16(const uint8_t* d, unsigned n) {
    uint16_t c = 0;
    for (; n; n--, d++) {
        c = (uint16_t)(c >> 8 | c << 8) ^ *d;
        c ^= (c & 0xFF) >> 4;
        c ^= (uint16_t)(c << 12);
        c ^= (uint16_t)((c & 0xFF) << 5);
    }
    return c;
}

// off the bus: a card lets go of MISO only at the next clock after its chip select
static void done(const sly_spi_t* s) { s->select(false); (void)in(s); }

// A command and its R1 answer (0xFF: none). The card stays selected: what follows R1 is the caller's.
static uint8_t command(const sly_spi_t* s, uint8_t cmd, uint32_t arg) {
    uint8_t f[6] = { (uint8_t)(0x40 | cmd), (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8), (uint8_t)arg, 0 };
    f[5] = crc7(f, 5);
    s->select(true);
    (void)in(s);
    s->xfer(f, NULL, 6);
    for (int i = 0; i < 16; i++) {
        uint8_t r = in(s);
        if (!(r & 0x80)) return r;
    }
    return 0xFF;
}
static uint8_t simple(const sly_spi_t* s, uint8_t cmd, uint32_t arg) { uint8_t r = command(s, cmd, arg); done(s); return r; }

int sly_sd_open(const sly_block_t* b) {
    const sly_spi_t* s = b->priv;
    s->open();
    if (s->speed) s->speed(false);                  // at most 400 kHz until it is ready
    s->select(false);
    for (int i = 0; i < 10; i++) (void)in(s);       // 74 clocks or more to wake up
    uint8_t r = 0xFF;
    for (int i = 0; i < 10 && r != 0x01; i++) r = simple(s, 0, 0);      // GO_IDLE_STATE, into SPI mode
    if (r != 0x01) return SLY_E_TIMEOUT;
    r = command(s, 8, 0x1AA);                       // SEND_IF_COND: 2.7-3.6 V, and an echo
    bool v2 = r == 0x01;
    uint32_t echo = 0;
    for (int i = 0; v2 && i < 4; i++) echo = echo << 8 | in(s);
    done(s);
    if (v2 && (echo & 0xFFF) != 0x1AA) return SLY_E_UNSUPP;
    simple(s, 59, 1);                               // CRC_ON_OFF
    for (uint32_t n = 0;; n++) {                    // the card starts up: a second at most
        if (n == WAIT_BYTES / 20) return SLY_E_TIMEOUT;
        feed(0);
        r = simple(s, 55, 0);                       // APP_CMD
        if (r > 0x01) return SLY_E_UNSUPP;          // (an MMC card doesn't know it)
        r = simple(s, 41, v2 ? 0x40000000u : 0);    // SD_SEND_OP_COND: we take high capacity ones
        if (r == 0x00) break;
        if (r != 0x01) return SLY_E_UNSUPP;
    }
    by_block = false;
    if (v2) {
        r = command(s, 58, 0);                      // READ_OCR: bit 30, high capacity
        uint8_t ocr = in(s);
        for (int i = 0; i < 3; i++) (void)in(s);
        done(s);
        if (r != 0x00) return SLY_E_IO;
        by_block = ocr & 0x40;
    }
    if (!by_block && simple(s, 16, SLY_BLOCK_SIZE) != 0x00) return SLY_E_UNSUPP;    // SET_BLOCKLEN
    if (s->speed) s->speed(true);
    return SLY_OK;
}

static int read_once(const sly_spi_t* s, uint32_t lba, uint8_t* out) {
    if (!by_block && lba > 0xFFFFFFFFu / SLY_BLOCK_SIZE) return SLY_E_BADARG;
    int rc = SLY_E_IO;
    if (command(s, 17, by_block ? lba : lba * SLY_BLOCK_SIZE) == 0x00) {            // READ_SINGLE_BLOCK
        uint8_t t = 0xFF;
        for (uint32_t n = 0; t == 0xFF && n < WAIT_BYTES; n++) { t = in(s); feed(n); }
        if (t == 0xFE) {                            // the data follows (anything else is an error code)
            uint8_t c[2];
            s->xfer(NULL, out, SLY_BLOCK_SIZE);
            s->xfer(NULL, c, 2);
            if (crc16(out, SLY_BLOCK_SIZE) == (uint16_t)(c[0] << 8 | c[1])) rc = SLY_OK;
        }
    }
    done(s);
    return rc;
}

int sly_sd_read(const sly_block_t* b, uint32_t lba, uint8_t out[SLY_BLOCK_SIZE]) {
    int rc = SLY_E_IO;
    for (int i = 0; i < TRIES && rc == SLY_E_IO; i++) rc = read_once(b->priv, lba, out);
    feed(0);
    return rc;
}

void sly_sd_close(const sly_block_t* b) {
    const sly_spi_t* s = b->priv;
    done(s);
    if (s->close) s->close();
}
