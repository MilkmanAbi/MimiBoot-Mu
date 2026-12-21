/*
 * Host test: an SPI flash and an SD card on the same SCK, MOSI and MISO, each with its
 * own chip select, both drivers over drivers/spi/gpio-spi.c on a model of the vendor's
 * GPIO block. What an update from a card does on such a board: read the card, write the
 * flash, over and over; and the flash used again after the card's pins were let go.
 * The two chips are small models (sim_spinor.c and sim_sdcard.c have the strict ones);
 * this one is about who is on the wires.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sly/block.h"
#include "sly/kernel.h"
#include "sly/spi-nor.h"

enum { FLASH, CARD };
static uint8_t dev_out[2], mem[1u << 16];
static struct { uint8_t cmd[6]; uint32_t n; bool wel; int busy; } f;
static struct { uint8_t cmd[6], q[600]; int ncmd, qn, qi; bool up, app; } c;
static int violations_card, flash_noise;
static uint8_t pattern(uint32_t lba, int i) { return (uint8_t)(lba * 29u + (uint32_t)i * 5u); }
static uint16_t crc16(const uint8_t* d, int n) {
    unsigned r = 0;
    for (int i = 0; i < n * 8; i++) { unsigned bit = (d[i / 8] >> (7 - i % 8)) & 1, top = (r >> 15) & 1; r = (r << 1) & 0xFFFF; if (bit ^ top) r ^= 0x1021; }
    return (uint16_t)r;
}

static void dev_select(int i) { if (i == FLASH) f.n = 0; else c.ncmd = c.qn = c.qi = 0; }
static void dev_end(int i, bool whole) {
    if (i == CARD) { if (!whole) violations_card++; return; }
    uint32_t a = ((uint32_t)f.cmd[1] << 16 | (uint32_t)f.cmd[2] << 8 | f.cmd[3]) % sizeof mem;
    if (!whole) flash_noise++;
    if (f.cmd[0] == 0x06) f.wel = true;
    else if (f.cmd[0] == 0x20 && f.n == 4 && f.wel) { memset(mem + a - a % 4096, 0xFF, 4096); f.wel = false; f.busy = 9; }
    else if (f.cmd[0] == 0x02 && f.n > 4) { f.wel = false; f.busy = 2; }
}
static void dev_byte(int d, uint8_t b) {
    dev_out[d] = 0xFF;
    if (d == FLASH) {
        uint32_t i = f.n++, a = ((uint32_t)f.cmd[1] << 16 | (uint32_t)f.cmd[2] << 8 | f.cmd[3]);
        static const uint8_t id[3] = { 0xEF, 0x40, 0x16 };
        if (i < 4) f.cmd[i] = b;
        if (i == 3) a = (a & ~0xFFu) | b;
        if (f.cmd[0] == 0x9F && i < 3) dev_out[d] = id[i];
        if (f.cmd[0] == 0x05) { dev_out[d] = (uint8_t)((f.busy ? 1 : 0) | (f.wel ? 2 : 0)); if (f.busy && i) f.busy--; }
        if (f.cmd[0] == 0x03 && i >= 3) dev_out[d] = mem[(a + i - 3) % sizeof mem];
        if (f.cmd[0] == 0x02 && i >= 4 && f.wel) mem[(a + i - 4) % sizeof mem] &= b;
        return;
    }
    if (c.qi < c.qn) { dev_out[d] = c.q[c.qi++]; return; }
    if (!c.ncmd && (b & 0xC0) != 0x40) return;
    c.cmd[c.ncmd++] = b;
    if (c.ncmd < 6) return;
    uint8_t n = c.cmd[0] & 0x3F, idle = c.up ? 0 : 1;
    uint32_t arg = (uint32_t)c.cmd[1] << 24 | (uint32_t)c.cmd[2] << 16 | (uint32_t)c.cmd[3] << 8 | c.cmd[4];
    c.ncmd = c.qn = c.qi = 0;
    c.q[c.qn++] = 0xFF;
    if (n == 0) { c.up = false; c.q[c.qn++] = 1; }
    else if (n == 8) { uint8_t r[5] = { idle, 0, 0, 1, 0xAA }; memcpy(c.q + c.qn, r, 5); c.qn += 5; }
    else if (n == 41 && c.app) { c.up = true; c.q[c.qn++] = 0; }
    else if (n == 58) { uint8_t r[5] = { idle, 0xC0, 0xFF, 0x80, 0 }; memcpy(c.q + c.qn, r, 5); c.qn += 5; }
    else if (n == 17 && c.up) {
        c.q[c.qn++] = 0; c.q[c.qn++] = 0xFF; c.q[c.qn++] = 0xFE;
        for (int i = 0; i < 512; i++) c.q[c.qn + i] = pattern(arg, i);
        uint16_t k = crc16(c.q + c.qn, 512);
        c.qn += 512;
        c.q[c.qn++] = (uint8_t)(k >> 8); c.q[c.qn++] = (uint8_t)k;
    } else c.q[c.qn++] = idle;
    c.app = n == 55;
}

#define SIM_PORT(w) SLY_CARD_##w##_PORT
#define SIM_PIN(w)  SLY_CARD_##w##_PIN
#define SIM_DEVS 2
#define SIM_CS_PORT(i)  ((i) == FLASH ? SLY_EXT_CS_PORT : SLY_CARD_CS_PORT)
#define SIM_CS_PIN(i)   ((i) == FLASH ? SLY_EXT_CS_PIN : SLY_CARD_CS_PIN)
#define DEV_THERE(i)    true
#define DEV_SELECT(i)   dev_select(i)
#define DEV_BYTE(i, b)  dev_byte(i, b)
#define DEV_END(i, w)   dev_end(i, w)
#define DEV_OUT(i)      dev_out[i]
#include "tests/sim_gpio.h"

static int checks, fails;
#define CHECK(x, what) do { checks++; if (!(x)) { fails++; printf("  FAIL %s (line %d)\n", what, __LINE__); } } while (0)
static const sly_spi_nor_t chip = { &sly_gpio_spi, sizeof mem };
static const sly_flash_t flash = SLY_SPI_NOR("spi", &chip);
static const sly_block_t card = SLY_SD_CARD("sd", &sly_card_spi);

static bool block_ok(uint32_t lba, const uint8_t* b) { for (int i = 0; i < 512; i++) if (b[i] != pattern(lba, i)) return false; return true; }

int main(void) {
    uint8_t b[512], back[512];
    for (uint32_t i = 0; i < sizeof mem; i++) mem[i] = (uint8_t)(i * 3 + 1);
    CHECK(flash.read(&flash, 100, b, 200) == SLY_OK && !memcmp(b, mem + 100, 200), "the flash first");
    CHECK(card.open(&card) == SLY_OK && card.read(&card, 7, b) == SLY_OK && block_ok(7, b), "then the card");
    CHECK(flash.read(&flash, 300, b, 200) == SLY_OK && !memcmp(b, mem + 300, 200), "the flash, with the card open");

    /* an install: card, flash, card, flash ... */
    CHECK(flash.erase(&flash, 0x4000, 0x2000) == SLY_OK, "erase");
    bool good = true;
    for (uint32_t k = 0; k < 16; k++) {
        good &= card.read(&card, 40 + k, b) == SLY_OK && block_ok(40 + k, b);
        good &= flash.program(&flash, 0x4000 + k * 512, b, 512) == SLY_OK;
    }
    for (uint32_t k = 0; k < 16; k++) good &= flash.read(&flash, 0x4000 + k * 512, back, 512) == SLY_OK && block_ok(40 + k, back);
    CHECK(good, "16 blocks from the card to the flash");

    /* the card is let go: its pins are the flash's too, and it has to take them again by itself */
    card.close(&card);
    CHECK(!output[SLY_CARD_SCK_PORT][SLY_CARD_SCK_PIN], "the shared pins are released");
    CHECK(flash.read(&flash, 100, b, 200) == SLY_OK && !memcmp(b, mem + 100, 200), "the flash works on after the card is closed");
    CHECK(flash.erase(&flash, 0x6000, 0x1000) == SLY_OK && flash.program(&flash, 0x6000, back, 512) == SLY_OK && !memcmp(mem + 0x6000, back, 512), "writes too");
    CHECK(card.open(&card) == SLY_OK && card.read(&card, 9, b) == SLY_OK && block_ok(9, b), "and the card after that");
    card.close(&card);
    sly_gpio_spi.close();
    bool loose = true;
    for (int p = 0; p < N; p++) for (int i = 0; i < 32; i++) loose &= !output[p][i];
    CHECK(loose, "every pin released before an image starts");
    CHECK(!collisions, "never both on MISO");
    CHECK(!violations_card && !flash_noise, "no half bytes for either");
    CHECK(!violations, "GPIO registers used as they are");
    printf("SPI flash and SD card on the same %s pins: %d checks, %d failed\n", NAME, checks, fails);
    return fails != 0;
}
