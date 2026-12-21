/* One SPI bus on GPIO pins: included by gpio-spi.c with BUS(name), PIN(SCK / MOSI / MISO / CS)
 * and, where they apply, HIGH_PINS, OTHER_CS (another device that may share the wires) and
 * SLOW_CLOCK (a bus that starts at 400 kHz or less). */
#ifdef HIGH_PINS
static const uint8_t BUS(high)[][2] = HIGH_PINS;
#endif
#ifdef SLOW_CLOCK
static bool BUS(slow);
static void BUS(speed)(bool fast) { BUS(slow) = !fast; }
// half a clock at 400 kHz or below: a turn of the loop is 4 cycles at least
static void BUS(half)(void) {
    if (BUS(slow))
        for (volatile uint32_t i = 0; i < SLY_CLOCK_HZ / (2u * 400000u * 4u) + 1u; i++) {}
}
#define HALF() BUS(half)()
#else
#define HALF() ((void)0)
#endif

static void BUS(open)(void) {
    out(PIN(CS), true);
#ifdef OTHER_CS
    out(OTHER_CS, true);
#endif
    out(PIN(SCK), false);
    out(PIN(MOSI), true);
    in_up(PIN(MISO));                           // so a device that isn't there reads 0xFF, not noise
#ifdef HIGH_PINS
    for (unsigned i = 0; i < sizeof BUS(high) / sizeof BUS(high)[0]; i++) out(BUS(high)[i][0], BUS(high)[i][1], true);
#endif
}

static void BUS(select)(bool on) {
    if (!on) pin_write(PIN(SCK), false);
    pin_write(PIN(CS), !on);
}

static void BUS(xfer)(const uint8_t* tx, uint8_t* rx, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t o = tx ? tx[i] : 0xFF, v = 0;
        for (int b = 0; b < 8; b++, o = (uint8_t)(o << 1)) {
            pin_write(PIN(MOSI), o & 0x80u);
            HALF();
            pin_write(PIN(SCK), true);          // both ends sample on this edge
            HALF();
            v = (uint8_t)(v << 1 | pin_read(PIN(MISO)));
            pin_write(PIN(SCK), false);
        }
        if (rx) rx[i] = v;
    }
}

static void BUS(close)(void) {
    release(PIN(SCK));
    release(PIN(MOSI));
    release(PIN(MISO));
    release(PIN(CS));
#ifdef HIGH_PINS
    for (unsigned i = 0; i < sizeof BUS(high) / sizeof BUS(high)[0]; i++) release(BUS(high)[i][0], BUS(high)[i][1]);
#endif
}
#undef HALF
