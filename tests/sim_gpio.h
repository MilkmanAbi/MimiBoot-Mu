/*
 * For host tests of SPI devices on GPIO pins (tests/sim_spinor.c, sim_sdcard.c):
 * models of the vendors' GPIO blocks, and an SPI mode 0 slave on four of the pins.
 *
 * The test that includes this defines SIM_PORT(w) and SIM_PIN(w) for SCK, MOSI, MISO
 * and CS, and the device: dev_there(), dev_select() (chip select went low),
 * dev_byte(b) (a byte came in; dev_out is what goes out during the next one) and
 * dev_end(whole) (chip select went high; whole: not in the middle of a byte).
 * For several devices on the same wires (tests/sim_shared.c) it defines SIM_DEVS, their
 * chip selects SIM_CS_PORT(i) / SIM_CS_PIN(i), and the DEV_ macros below by number.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "sly/soc.h"

/* ---- the wires ----------------------------------------------------------------- */
#define N 8
static bool level[N][32], output[N][32], pullup[N][32];
#ifndef SIM_DEVS
#define SIM_DEVS 1
#define SIM_CS_PORT(i)  SIM_PORT(CS)
#define SIM_CS_PIN(i)   SIM_PIN(CS)
#define DEV_THERE(i)    dev_there()
#define DEV_SELECT(i)   dev_select()
#define DEV_BYTE(i, b)  dev_byte(b)
#define DEV_END(i, w)   dev_end(w)
#define DEV_OUT(i)      dev_out
#endif
static struct { bool cs, sck; uint8_t in, out; int nbits; } bus[SIM_DEVS];
static uint32_t clocks_high;                    /* with every chip select high */
static int collisions;                          /* two devices on MISO at once */
#define PIN(w) level[SIM_PORT(w)][SIM_PIN(w)]
#define DRV(w) output[SIM_PORT(w)][SIM_PIN(w)]

static bool miso(void) {
    int drive = 0;
    bool v = pullup[SIM_PORT(MISO)][SIM_PIN(MISO)];             /* when nobody drives it */
    if (DRV(MISO)) return PIN(MISO);
    for (int i = 0; i < SIM_DEVS; i++)
        if (bus[i].cs && DEV_THERE(i)) { v = (bus[i].out >> 7) & 1; drive++; }
    if (drive > 1) collisions++;
    return v;
}

static void wires(void) {                       /* something may have changed */
    bool sck = DRV(SCK) && PIN(SCK), any = false, edge = false;
    for (int i = 0; i < SIM_DEVS; i++) {
        /* a chip select nobody drives floats: boards have a pull-up there */
        bool cs = output[SIM_CS_PORT(i)][SIM_CS_PIN(i)] && !level[SIM_CS_PORT(i)][SIM_CS_PIN(i)];
        any |= cs;
        edge |= sck && !bus[i].sck;
        if (cs && !bus[i].cs) { bus[i].nbits = 0; bus[i].in = 0; bus[i].out = DEV_OUT(i) = 0xFF; bus[i].sck = sck; DEV_SELECT(i); }
        if (!cs && bus[i].cs) { bus[i].cs = false; bus[i].sck = sck; DEV_END(i, !bus[i].nbits); continue; }
        bus[i].cs = cs;
        if (sck == bus[i].sck) continue;
        bus[i].sck = sck;
        if (!cs) continue;
        if (sck) {                              /* rising: the device samples */
            bus[i].in = (uint8_t)(bus[i].in << 1 | (DRV(MOSI) && PIN(MOSI)));
            bus[i].nbits++;
        } else if (bus[i].nbits == 8) {         /* falling: it puts the next bit out */
            bus[i].nbits = 0;
            DEV_BYTE(i, bus[i].in);
            bus[i].out = DEV_OUT(i);
        } else {
            bus[i].out = (uint8_t)(bus[i].out << 1);
        }
    }
    if (edge && !any) clocks_high++;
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
    if (port == SIM_PORT(MISO)) v = (v & ~(1u << SIM_PIN(MISO))) | (uint32_t)miso() << SIM_PIN(MISO);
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
    if (port == SIM_PORT(MISO)) v = (v & ~(1u << SIM_PIN(MISO))) | (uint32_t)miso() << SIM_PIN(MISO);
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
    if (port == SIM_PORT(MISO)) v = (v & ~(1u << SIM_PIN(MISO))) | (uint32_t)miso() << SIM_PIN(MISO);
    return v;
}
#endif
