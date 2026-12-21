/* MimiBoot-Mu - STM32 pins: mode, write, read (F1's nibbles, or MODER) */
#ifndef SLY_STM32_GPIO_H
#define SLY_STM32_GPIO_H

#include "soc/st/stm32/stm32.h"

#define GPIO(port)  (SLY_GPIO_BASE + (uint32_t)(port) * SLY_GPIO_STRIDE)
enum { PIN_AF_OUT, PIN_IN_PULLUP, PIN_IN_PULLDOWN, PIN_OUT, PIN_ANALOG_RESET };

/* the port's clock: without it, its registers ignore writes */
__attribute__((unused)) static void pin_clock(int port) {
    WR32(SLY_RCC_BASE + SLY_GPIO_RCC_OFF, RD32(SLY_RCC_BASE + SLY_GPIO_RCC_OFF) | (1u << (SLY_GPIO_RCC_BIT0 + port)));
    (void)RD32(SLY_RCC_BASE + SLY_GPIO_RCC_OFF);                         // let it settle
}

__attribute__((unused)) static void pin_mode(int port, int pin, int mode, int af) {
    pin_clock(port);
    uint32_t g = GPIO(port);
#if SLY_GPIO_KIND == SLY_GPIO_F1
    (void)af;
    static const uint8_t nib[] = { 0xA, 0x8, 0x8, 0x2, 0x4 };           // AF push-pull 2 MHz, in pull, in pull, out 2 MHz, floating (reset)
    uint32_t reg = g + (pin < 8 ? 0x00 : 0x04), sh = (uint32_t)(pin & 7) * 4;
    WR32(reg, (RD32(reg) & ~(0xFu << sh)) | ((uint32_t)nib[mode] << sh));
    if (mode == PIN_IN_PULLUP) WR32(g + 0x10, 1u << pin);             // BSRR: ODR=1 selects pull-up
    if (mode == PIN_IN_PULLDOWN) WR32(g + 0x10, 1u << (pin + 16));
#else
    static const uint8_t moder[] = { 2, 0, 0, 1, 3 };
    uint32_t sh = (uint32_t)pin * 2;
    if (mode == PIN_AF_OUT) {
        uint32_t afr = g + (pin < 8 ? 0x20 : 0x24), ash = (uint32_t)(pin & 7) * 4;
        WR32(afr, (RD32(afr) & ~(0xFu << ash)) | ((uint32_t)af << ash));
        WR32(g + 0x08, (RD32(g + 0x08) & ~(3u << sh)) | (1u << sh));   // OSPEEDR: medium
    }
    uint32_t pull = mode == PIN_IN_PULLUP ? 1u : mode == PIN_IN_PULLDOWN ? 2u : 0u;
    WR32(g + 0x0C, (RD32(g + 0x0C) & ~(3u << sh)) | (pull << sh));   // PUPDR
    WR32(g + 0x00, (RD32(g + 0x00) & ~(3u << sh)) | ((uint32_t)moder[mode] << sh));
#endif
}

__attribute__((unused)) static void pin_write(int port, int pin, bool high) {
    uint32_t bsrr = GPIO(port) + (SLY_GPIO_KIND == SLY_GPIO_F1 ? 0x10 : 0x18);
    WR32(bsrr, high ? 1u << pin : 1u << (pin + 16));
}

__attribute__((unused)) static bool pin_read(int port, int pin) {
    uint32_t idr = GPIO(port) + (SLY_GPIO_KIND == SLY_GPIO_F1 ? 0x08 : 0x10);
    return (RD32(idr) >> pin) & 1u;
}

#endif
