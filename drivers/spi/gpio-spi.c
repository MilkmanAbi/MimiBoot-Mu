/*
 * Slyvixen - SPI mode 0 on four GPIO pins
 *
 * No SPI controller: any pins do, nothing to set up per chip, and nothing an app
 * has to undo. About 25 cycles a bit: 40 KB/s on an 8 MHz part, 300 at 64 MHz. That
 * is enough here: while the image to boot is already in the run slot, only the slots'
 * headers are read from the external flash.
 *
 * SLY_EXT_{SCK,MOSI,MISO,CS}_{PORT,PIN} come from the build, and SLY_EXT_HIGH, the
 * pins to hold high (WP# and HOLD# where a board wires them to the MCU).
 */
#include "sly/kernel.h"
#include "sly/soc.h"
#include "sly/spi-nor.h"

#if defined(SLY_VENDOR_STM32)
#include "soc/st/stm32/gpio.h"
static void out(int port, int pin, bool high) { pin_clock(port); pin_write(port, pin, high); pin_mode(port, pin, PIN_OUT, 0); }
static void in_up(int port, int pin) { pin_mode(port, pin, PIN_IN_PULLUP, 0); }
static void release(int port, int pin) { pin_mode(port, pin, PIN_ANALOG_RESET, 0); }
#elif defined(SLY_VENDOR_NRF)
#define GPIO(port)          (0x50000000u + 0x300u * (uint32_t)(port))
#define PIN_CNF(port, pin)  (GPIO(port) + 0x700u + 4u * (uint32_t)(pin))
static void pin_write(int port, int pin, bool high) { WR32(GPIO(port) + (high ? 0x508u : 0x50Cu), 1u << pin); }
static bool pin_read(int port, int pin) { return (RD32(GPIO(port) + 0x510u) >> pin) & 1u; }
static void out(int port, int pin, bool high) { pin_write(port, pin, high); WR32(PIN_CNF(port, pin), 3u); }  /* output, input off */
static void in_up(int port, int pin) { WR32(PIN_CNF(port, pin), 3u << 2); }                                  /* input, pull-up */
static void release(int port, int pin) { WR32(PIN_CNF(port, pin), 2u); pin_write(port, pin, false); }        /* reset value */
#elif defined(SLY_VENDOR_SAMD)
#define GRP(port)           ((SLY_SAMD_SERIES == 21 ? 0x41004400u : 0x41008000u) + 0x80u * (uint32_t)(port))
static void pin_write(int port, int pin, bool high) { WR32(GRP(port) + (high ? 0x18u : 0x14u), 1u << pin); }
static bool pin_read(int port, int pin) { return (RD32(GRP(port) + 0x20u) >> pin) & 1u; }
static void out(int port, int pin, bool high) {
    pin_write(port, pin, high);
    WR8(GRP(port) + 0x40u + (uint32_t)pin, 0);                    /* PINCFG: a plain GPIO */
    WR32(GRP(port) + 0x08u, 1u << pin);                           /* DIRSET */
}
static void in_up(int port, int pin) {
    WR32(GRP(port) + 0x04u, 1u << pin);                           /* DIRCLR */
    pin_write(port, pin, true);                                     /* pull up, not down */
    WR8(GRP(port) + 0x40u + (uint32_t)pin, 0x02u | 0x04u);        /* INEN, PULLEN */
}
static void release(int port, int pin) {
    WR8(GRP(port) + 0x40u + (uint32_t)pin, 0);
    WR32(GRP(port) + 0x04u, 1u << pin);
    pin_write(port, pin, false);
}
#else
#error "no GPIO for this vendor"
#endif

#ifdef SLY_EXT_HIGH
static const uint8_t high[][2] = SLY_EXT_HIGH;
#endif

static void spi_open(void) {
    out(SLY_EXT_CS_PORT, SLY_EXT_CS_PIN, true);
    out(SLY_EXT_SCK_PORT, SLY_EXT_SCK_PIN, false);
    out(SLY_EXT_MOSI_PORT, SLY_EXT_MOSI_PIN, true);
    in_up(SLY_EXT_MISO_PORT, SLY_EXT_MISO_PIN);                     // so a chip that isn't there reads 0xFF, not noise
#ifdef SLY_EXT_HIGH
    for (unsigned i = 0; i < sizeof high / sizeof high[0]; i++) out(high[i][0], high[i][1], true);
#endif
}

static void spi_select(bool on) {
    if (!on) pin_write(SLY_EXT_SCK_PORT, SLY_EXT_SCK_PIN, false);
    pin_write(SLY_EXT_CS_PORT, SLY_EXT_CS_PIN, !on);
}

static void spi_xfer(const uint8_t* tx, uint8_t* rx, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t o = tx ? tx[i] : 0xFF, v = 0;
        for (int b = 0; b < 8; b++, o = (uint8_t)(o << 1)) {
            pin_write(SLY_EXT_MOSI_PORT, SLY_EXT_MOSI_PIN, o & 0x80u);
            pin_write(SLY_EXT_SCK_PORT, SLY_EXT_SCK_PIN, true);      // both ends sample on this edge
            v = (uint8_t)(v << 1 | pin_read(SLY_EXT_MISO_PORT, SLY_EXT_MISO_PIN));
            pin_write(SLY_EXT_SCK_PORT, SLY_EXT_SCK_PIN, false);
        }
        if (rx) rx[i] = v;
    }
}

const sly_spi_t sly_gpio_spi = { spi_open, spi_select, spi_xfer };

void sly_gpio_spi_release(void) {
    release(SLY_EXT_SCK_PORT, SLY_EXT_SCK_PIN);
    release(SLY_EXT_MOSI_PORT, SLY_EXT_MOSI_PIN);
    release(SLY_EXT_MISO_PORT, SLY_EXT_MISO_PIN);
    release(SLY_EXT_CS_PORT, SLY_EXT_CS_PIN);
#ifdef SLY_EXT_HIGH
    for (unsigned i = 0; i < sizeof high / sizeof high[0]; i++) release(high[i][0], high[i][1]);
#endif
}
