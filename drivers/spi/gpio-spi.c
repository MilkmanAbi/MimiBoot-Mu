/*
 * MimiBoot-Mu - SPI mode 0 on four GPIO pins
 *
 * No SPI controller: any pins do, nothing to set up per chip, and nothing an app
 * has to undo. About 25 cycles a bit: 40 KB/s on an 8 MHz part, 300 at 64 MHz. That
 * is enough here: while the image to boot is already in the run slot, only the slots'
 * headers are read from the external flash.
 *
 * There can be two of them, the external flash's (SLY_EXT_{SCK,MOSI,MISO,CS}_{PORT,PIN},
 * from the build) and the SD card's (SLY_CARD_...), on pins of their own or sharing all
 * but the chip select. SLY_EXT_HIGH: pins to hold high (WP# and HOLD#, where a board
 * wires them to the MCU). The code is in drivers/spi/gpio-bus.h, once per bus, so that
 * the pins are constants in it.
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

#if CONFIG_EXT_FLASH
#define BUS(x)      ext_##x
#define PIN(w)      SLY_EXT_##w##_PORT, SLY_EXT_##w##_PIN
#ifdef SLY_EXT_HIGH
#define HIGH_PINS   SLY_EXT_HIGH
#endif
#if CONFIG_CARD_UPDATE
#define OTHER_CS    SLY_CARD_CS_PORT, SLY_CARD_CS_PIN
#endif
#include "drivers/spi/gpio-bus.h"
const sly_spi_t sly_gpio_spi = { ext_open, ext_select, ext_xfer, NULL, ext_close };
#undef BUS
#undef PIN
#undef HIGH_PINS
#undef OTHER_CS
#endif

#if CONFIG_CARD_UPDATE && !defined(SLY_CM_CLIENT)
#define BUS(x)      card_##x
#define PIN(w)      SLY_CARD_##w##_PORT, SLY_CARD_##w##_PIN
#define SLOW_CLOCK  1
#if CONFIG_EXT_FLASH
#define OTHER_CS    SLY_EXT_CS_PORT, SLY_EXT_CS_PIN
#endif
#include "drivers/spi/gpio-bus.h"
const sly_spi_t sly_card_spi = { card_open, card_select, card_xfer, card_speed, card_close };
#endif
