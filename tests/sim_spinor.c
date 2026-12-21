/*
 * Host test: drivers/flash/spi-nor.c over drivers/spi/gpio-spi.c, down to the
 * wires. The pin code runs against a model of the vendor's GPIO block; its four
 * pins go to a bit-level model of an SPI NOR chip (W25Q / MX25 / GD25 command
 * set). tests/test_sim_flash.py builds it for each GPIO block (-DSLY_HOST_SIM).
 *
 * The chip is strict: commands while it is busy or asleep are ignored (and
 * counted, unless they are the ones a driver has to probe with), programming
 * wraps in its page, erases need their alignment and the write latch, and a
 * clock edge with the pins the wrong way round shows as wrong data.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sly/kernel.h"
#include "sly/soc.h"
#include "sly/spi-nor.h"

#define SIZE (1u << 20)

/* ---- the chip ---------------------------------------------------------------- */
static uint8_t mem[SIZE];
static struct {
    bool present, asleep, wel, rsten, wp;       /* wp: status register locked by the WP# pin */
    uint8_t sr, id[3];                          /* sr: protection bits, quad enable */
    int busy;                                   /* status reads until the running erase / write is done */
    bool cs, sck;
    uint8_t in, out;
    int nbits, outbits;
    uint8_t cmd[4];
    uint32_t n, addr;                           /* bytes in this transaction */
    uint8_t page[256];
    bool touched[256];
    uint32_t vanish_after;                      /* data bytes read until the chip drops off the bus (0: never) */
    int stuck;                                  /* this bit of the next programmed byte doesn't take (-1: fine) */
} c;
static int erases4, erases64, programs, ignored, sr_writes;
static uint32_t held_high;                      /* extra pins driven high */

static void chip_byte(void) {                   /* a whole byte came in */
    uint8_t b = c.in;
    uint32_t i = c.n++;
    if (i < 4) c.cmd[i] = b;
    if (i == 3) c.addr = ((uint32_t)c.cmd[1] << 16 | (uint32_t)c.cmd[2] << 8 | c.cmd[3]) % SIZE;
    uint8_t op = c.cmd[0];
    c.out = 0xFF;
    if (!c.present) return;
    if (c.asleep && op != 0xAB) return;
    if (c.busy && op != 0x05) { if (i == 0 && op != 0x9F && op != 0xAB) ignored++; return; }
    if (op == 0x05) { c.out = (uint8_t)(c.sr | (c.busy ? 1 : 0) | (c.wel ? 2 : 0)); if (c.busy && i > 0) c.busy--; }
    else if (op == 0x9F) c.out = i < 3 ? c.id[i] : 0;
    else if (op == 0x03 && i >= 3) {
        c.out = mem[(c.addr + i - 3) % SIZE];
        if (c.vanish_after && !--c.vanish_after) c.present = false;
    } else if (op == 0x02 && i >= 4) {
        c.page[(c.addr + i - 4) % 256] = b;
        c.touched[(c.addr + i - 4) % 256] = true;
    }
}

static void chip_end(void) {                    /* chip select went high: commands take effect */
    uint8_t op = c.cmd[0];
    if (!c.present || !c.n || c.nbits) return;
    if (op == 0xAB) { c.asleep = false; return; }
    if (c.asleep || c.busy) return;
    bool rst = c.rsten;
    c.rsten = false;
    if (op == 0x06) c.wel = true;
    else if (op == 0x66) c.rsten = true;
    else if (op == 0x99 && rst) c.wel = false;
    else if (op == 0x01 && c.wel && c.n >= 2) { c.wel = false; sr_writes++; if (!c.wp) c.sr = c.cmd[1] & 0xFC; c.busy = 5; }
    else if (op == 0x02 && c.n > 4) {
        if (!c.wel) { ignored++; return; }
        c.wel = false;
        if (c.sr & 0x3C) return;                /* protected: nothing happens */
        programs++;
        uint32_t base = c.addr - c.addr % 256;
        for (int i = 0; i < 256; i++)
            if (c.touched[i]) {
                uint8_t was = mem[base + i];
                mem[base + i] &= c.page[i];
                if (c.stuck >= 0) { mem[base + i] |= was & (uint8_t)(1u << c.stuck); c.stuck = -1; }
            }
        c.busy = 3;
    } else if ((op == 0x20 || op == 0xD8) && c.n == 4) {
        if (!c.wel) { ignored++; return; }
        c.wel = false;
        if (c.sr & 0x3C) return;
        uint32_t sz = op == 0x20 ? 4096 : 65536;
        if (op == 0x20) erases4++; else erases64++;
        memset(mem + c.addr - c.addr % sz, 0xFF, sz);
        c.busy = 40;
    }
}

/* ---- the wires ----------------------------------------------------------------- */
#define N 8
static bool level[N][32], output[N][32], pullup[N][32];
#define PIN(w) level[SLY_EXT_##w##_PORT][SLY_EXT_##w##_PIN]
#define DRV(w) output[SLY_EXT_##w##_PORT][SLY_EXT_##w##_PIN]

static bool miso(void) {
    if (DRV(MISO)) return PIN(MISO);
    if (c.cs && c.present) return (c.out >> 7) & 1;
    return pullup[SLY_EXT_MISO_PORT][SLY_EXT_MISO_PIN];         /* nobody drives it */
}

static void wires(void) {                       /* something may have changed */
    bool cs = DRV(CS) && !PIN(CS), sck = DRV(SCK) && PIN(SCK);
    if (cs && !c.cs) { c.n = 0; c.nbits = c.outbits = 0; c.in = 0; c.out = 0xFF; memset(c.cmd, 0, 4); memset(c.touched, 0, sizeof c.touched); c.sck = sck; }
    if (!cs && c.cs) { c.cs = false; chip_end(); return; }
    c.cs = cs;
    if (!cs || sck == c.sck) { c.sck = sck; return; }
    c.sck = sck;
    if (sck) {                                  /* rising: the chip samples */
        c.in = (uint8_t)(c.in << 1 | (DRV(MOSI) && PIN(MOSI)));
        c.nbits++;
    } else if (c.nbits == 8) {                  /* falling: it puts the next bit out */
        c.nbits = 0;
        chip_byte();
    } else {
        c.out = (uint8_t)(c.out << 1);
    }
}

/* ---- the GPIO blocks ------------------------------------------------------------- */
static int violations;
static void violate(const char* w, uint32_t a) { violations++; fprintf(stderr, "  model: %s (0x%08x)\n", w, (unsigned)a); }
static void set_bits(int port, uint32_t v, bool high) { for (int i = 0; i < 32; i++) if (v >> i & 1) level[port][i] = high; }

#if defined(SLY_VENDOR_NRF)
#define NAME "nRF"
void sim_wr(uint32_t a, uint32_t v, unsigned bits) {
    uint32_t off = a - 0x50000000u, port = off / 0x300, r = off % 0x300;
    if (off >= 0x600) { off -= 0x500; port = off / 0x300; }
    port = (a - 0x50000500u) / 0x300u;
    r = a - 0x50000000u - port * 0x300u;
    if (bits != 32 || port > 1) { violate("write", a); return; }
    if (r == 0x508) set_bits((int)port, v, true);
    else if (r == 0x50C) set_bits((int)port, v, false);
    else if (r >= 0x700 && r < 0x780) {
        int pin = (int)(r - 0x700) / 4;
        output[port][pin] = v & 1;
        pullup[port][pin] = ((v >> 2) & 3) == 3 && !(v & 2);
    } else violate("write", a);
    wires();
}
uint32_t sim_rd(uint32_t a, unsigned bits) {
    uint32_t port = (a - 0x50000500u) / 0x300u, r = a - 0x50000000u - port * 0x300u;
    if (bits != 32 || port > 1 || r != 0x510) { violate("read", a); return 0; }
    uint32_t v = 0;
    for (int i = 0; i < 32; i++) v |= (uint32_t)level[port][i] << i;
    if (port == SLY_EXT_MISO_PORT) v = (v & ~(1u << SLY_EXT_MISO_PIN)) | (uint32_t)miso() << SLY_EXT_MISO_PIN;
    return v;
}
#elif defined(SLY_VENDOR_SAMD)
#define NAME "SAM D"
#define PORTS (SLY_SAMD_SERIES == 21 ? 0x41004400u : 0x41008000u)
void sim_wr(uint32_t a, uint32_t v, unsigned bits) {
    uint32_t port = (a - PORTS) / 0x80, r = (a - PORTS) % 0x80;
    if (a < PORTS || port > 3) { violate("write", a); return; }
    if (r == 0x04) { for (int i = 0; i < 32; i++) if (v >> i & 1) output[port][i] = false; }
    else if (r == 0x08) { for (int i = 0; i < 32; i++) if (v >> i & 1) output[port][i] = true; }
    else if (r == 0x14) set_bits((int)port, v, false);
    else if (r == 0x18) set_bits((int)port, v, true);
    else if (r >= 0x40 && r < 0x60 && bits == 8) pullup[port][r - 0x40] = (v & 6) == 6 && level[port][r - 0x40];
    else violate("write", a);
    wires();
}
uint32_t sim_rd(uint32_t a, unsigned bits) {
    uint32_t port = (a - PORTS) / 0x80, r = (a - PORTS) % 0x80, v = 0;
    if (bits != 32 || r != 0x20 || port > 3) { violate("read", a); return 0; }
    for (int i = 0; i < 32; i++) v |= (uint32_t)level[port][i] << i;
    if (port == SLY_EXT_MISO_PORT) v = (v & ~(1u << SLY_EXT_MISO_PIN)) | (uint32_t)miso() << SLY_EXT_MISO_PIN;
    return v;
}
#else
#define NAME (SLY_GPIO_KIND == SLY_GPIO_F1 ? "STM32F1" : "STM32")
#include "soc/st/stm32/stm32.h"
static uint32_t regs[N][16], rcc;
void sim_wr(uint32_t a, uint32_t v, unsigned bits) {
    if (bits != 32) violate("narrow write", a);
    if (a == SLY_RCC_BASE + SLY_GPIO_RCC_OFF) { rcc = v; return; }
    uint32_t port = (a - SLY_GPIO_BASE) / SLY_GPIO_STRIDE, r = (a - SLY_GPIO_BASE) % SLY_GPIO_STRIDE;
    if (a < SLY_GPIO_BASE || port >= N || r > 0x24) { violate("write", a); return; }
    if (!(rcc >> (SLY_GPIO_RCC_BIT0 + port) & 1)) { violate("port written without its clock", a); return; }
#if SLY_GPIO_KIND == SLY_GPIO_F1
    if (r == 0x10) { set_bits((int)port, v & 0xFFFF, true); set_bits((int)port, v >> 16, false); }
    else if (r <= 4) {
        regs[port][r / 4] = v;
        for (int i = 0; i < 8; i++) {
            int pin = i + (r ? 8 : 0);
            uint32_t nib = v >> (4 * i) & 0xF;
            output[port][pin] = nib & 3;
            if ((nib & 3) && (nib & 0xC)) violate("not a plain push-pull output", a);
        }
    } else violate("write", a);
    for (int i = 0; i < 16; i++) pullup[port][i] = (regs[port][i / 8] >> (4 * (i % 8)) & 0xF) == 8 && level[port][i];
#else
    if (r == 0x18) { set_bits((int)port, v & 0xFFFF, true); set_bits((int)port, v >> 16, false); }
    else if (r == 0x00 || r == 0x0C) {
        regs[port][r / 4] = v;
        for (int i = 0; i < 16; i++) { output[port][i] = (regs[port][0] >> (2 * i) & 3) == 1; pullup[port][i] = (regs[port][3] >> (2 * i) & 3) == 1; }
    } else violate("write", a);
#endif
    wires();
}
uint32_t sim_rd(uint32_t a, unsigned bits) {
    (void)bits;
    if (a == SLY_RCC_BASE + SLY_GPIO_RCC_OFF) return rcc;
    uint32_t port = (a - SLY_GPIO_BASE) / SLY_GPIO_STRIDE, r = (a - SLY_GPIO_BASE) % SLY_GPIO_STRIDE, v = 0;
    if (a < SLY_GPIO_BASE || port >= N || r > 0x24) { violate("read", a); return 0; }
    if (r != (SLY_GPIO_KIND == SLY_GPIO_F1 ? 0x08 : 0x10)) return regs[port][r / 4];
    for (int i = 0; i < 16; i++) v |= (uint32_t)level[port][i] << i;
    if (port == SLY_EXT_MISO_PORT) v = (v & ~(1u << SLY_EXT_MISO_PIN)) | (uint32_t)miso() << SLY_EXT_MISO_PIN;
    return v;
}
#endif

/* ------------------------------------------------------------------------------------- */
static int checks, fails;
#define CHECK(x, what) do { checks++; if (!(x)) { fails++; printf("  FAIL %s (line %d)\n", what, __LINE__); } } while (0)
static const sly_spi_nor_t chip = { &sly_gpio_spi, SIZE };
static const sly_flash_t f = SLY_SPI_NOR("spi", &chip);
static uint8_t buf[70000], back[70000];

static bool all(uint32_t off, uint32_t n, uint8_t v) { while (n--) if (mem[off++] != v) return false; return true; }
static int rd(uint32_t off, size_t n) { memset(back, 0x55, sizeof back); return f.read(&f, off, back, n); }

int main(void) {
    for (uint32_t i = 0; i < SIZE; i++) mem[i] = (uint8_t)(i * 7 + (i >> 8) * 13);
    for (uint32_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 31 + (i >> 7) + 1);
    c.stuck = -1;
    c.id[0] = 0xEF; c.id[1] = 0x40; c.id[2] = 0x14;

    /* no chip: an error, never "empty" */
    CHECK(rd(0, 256) == SLY_E_IO, "nothing on the bus: an error");
    CHECK(f.erase(&f, 0, 4096) == SLY_E_IO && f.program(&f, 0, buf, 256) == SLY_E_IO, "... for writes too");

    /* asleep, and in the middle of an erase the app started: woken and waited for */
    c.present = c.asleep = true;
    c.busy = 300;
    CHECK(rd(0x1234, 300) == SLY_OK && !memcmp(back, mem + 0x1234, 300), "woken from deep power-down, waited for, read");
    CHECK(rd(SIZE - 5000, 5000) == SLY_OK && !memcmp(back, mem + SIZE - 5000, 5000), "a long read at the end");
    CHECK(rd(SIZE - 10, 11) == SLY_E_BADARG, "past the end");

    /* erase: 4 KB and 64 KB commands, the neighbours untouched */
    CHECK(f.erase(&f, 0xF000, 0x1000 + 0x10000 + 0x2000) == SLY_OK, "erase over a 64 KB block and its edges");
    CHECK(all(0xF000, 0x13000, 0xFF) && mem[0xEFFF] != 0xFF && mem[0x22000] == (uint8_t)(0x22000 * 7 + 0x220 * 13), "exactly that");
    CHECK(erases64 == 1 && erases4 == 3, "with the big command where it fits");
    CHECK(f.erase(&f, 0x800, 4096) == SLY_E_BADARG && f.erase(&f, 0, 100) == SLY_E_BADARG, "whole sectors only");

    /* program: pages, across a page boundary, blank pages skipped */
    CHECK(f.program(&f, 0x10000, buf, 65536) == SLY_OK && !memcmp(mem + 0x10000, buf, 65536), "64 KB");
    CHECK(rd(0x10000, 65536) == SLY_OK && !memcmp(back, buf, 65536), "reads back");
    CHECK(f.program(&f, 0x200F0, buf, 0x20) == SLY_OK && !memcmp(mem + 0x200F0, buf, 0x20) && all(0x20000, 0xF0, 0xFF), "over a page boundary: no wrap");
    int before = programs;
    memset(back, 0xFF, 256);
    CHECK(f.program(&f, 0x20800, back, 256) == SLY_OK && programs == before, "all ones: nothing to do");

    /* what didn't take is an error */
    c.stuck = 3;
    buf[0] = 0x00;
    CHECK(f.program(&f, 0x21000, buf, 256) == SLY_E_IO, "a bit that didn't program");
    CHECK(f.program(&f, 0x10000, buf + 1, 256) != SLY_OK || !memcmp(mem + 0x10000, buf + 1, 256), "over data: never a silent wrong result");

    /* protected blocks: cleared if they can be, the quad-enable bit kept; else an error */
    c.sr = 0x40 | 0x1C;
    CHECK(f.erase(&f, 0x30000, 4096) == SLY_OK && all(0x30000, 4096, 0xFF) && c.sr == 0x40, "block protection lifted, the other bits kept");
    c.sr = 0x1C;
    c.wp = true;
    CHECK(f.erase(&f, 0x31000, 4096) == SLY_E_IO && f.program(&f, 0x30000, buf + 1, 256) == SLY_E_IO, "protected by its WP# pin: errors");
    c.sr = 0; c.wp = false;

    /* gone in the middle of a read: what came after is not "erased flash" */
    c.vanish_after = 100;
    CHECK(rd(0x10000, 256) == SLY_E_IO, "drops off the bus during a read: an error");
    CHECK(rd(0x10000, 256) == SLY_E_IO, "still gone");
    c.present = true;
    CHECK(rd(0x10000, 256) == SLY_OK && !memcmp(back, mem + 0x10000, 256), "back again: found again");

    /* the pins it was told to hold, and all of them let go before an image starts */
    static const uint8_t high[][2] = SLY_EXT_HIGH;
    bool held = true, loose = true;
    for (unsigned i = 0; i < sizeof high / 2; i++) held &= output[high[i][0]][high[i][1]] && level[high[i][0]][high[i][1]];
    CHECK(held, "WP# and HOLD# held high");
    sly_gpio_spi_release();
    for (int p = 0; p < N; p++) for (int i = 0; i < 32; i++) loose &= !output[p][i];
    CHECK(loose, "every pin released");
    CHECK(rd(0x10000, 16) == SLY_OK && !memcmp(back, mem + 0x10000, 16), "and taken again when needed");

    (void)held_high;
    CHECK(!ignored, "no command sent while the chip was busy, or without the write latch");
    CHECK(!violations, "GPIO registers used as they are");
    printf("SPI NOR on %s pins: %d checks, %d failed\n", NAME, checks, fails);
    return fails != 0;
}
