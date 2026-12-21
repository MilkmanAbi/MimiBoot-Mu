/*
 * MimiBoot-Mu - SPI NOR flash: the command set every maker's chips share
 *
 * A chip that isn't there reads as all ones, exactly like an empty one. The
 * boot log would believe that and forget its images, so every operation first
 * asks the chip who it is (JEDEC id) and reports SLY_E_IO if it doesn't say the
 * same thing as before. The next try then starts over: wake it, reset it, look
 * again.
 *
 * A reset of the MCU doesn't reset the chip: it may be in deep power-down, or in
 * the middle of an erase the last app started. It is woken and waited for first.
 *
 * Erases are checked blank and writes read back (sly_flash_t's contract).
 */
#include "sly/spi-nor.h"
#include "sly/kernel.h"
#include "sly/soc.h"

#define CMD_WRSR    0x01
#define CMD_PP      0x02
#define CMD_READ    0x03
#define CMD_RDSR    0x05
#define CMD_WREN    0x06
#define CMD_SE      0x20            /* 4 KB */
#define CMD_BE      0xD8            /* 64 KB */
#define CMD_RSTEN   0x66
#define CMD_RST     0x99
#define CMD_RDID    0x9F
#define CMD_WAKE    0xAB            /* release from deep power-down */
#define SR_WIP      0x01u
#define SR_WEL      0x02u
#define SR_BP       0x3Cu           /* block protection (BP0..BP3; TB on some) */
#define SECTOR      4096u
#define BLOCK       65536u
#define PAGE        256u
#ifndef SLY_SPI_NOR_POLLS
#define SLY_SPI_NOR_POLLS 4000000u  /* status reads before giving up: over 10 s on the fastest bus here */
#endif

static uint8_t id[3];               /* what the chip said it is (one chip per build); 0 0 0: not found yet */

static void feed(void) {
#if !defined(SLY_CM_CLIENT) && !defined(SLY_HOST_SIM)
    mcu_wdt_feed();
#endif
}

static void cmd(const sly_spi_t* bus, const uint8_t* c, size_t nc, const uint8_t* tx, uint8_t* rx, size_t n) {
    bus->select(true);
    bus->xfer(c, NULL, nc);
    if (n) bus->xfer(tx, rx, n);
    bus->select(false);
}
static void cmd1(const sly_spi_t* bus, uint8_t c) { cmd(bus, &c, 1, NULL, NULL, 0); }

static uint8_t status(const sly_spi_t* bus) {
    const uint8_t c = CMD_RDSR;
    uint8_t s;
    cmd(bus, &c, 1, NULL, &s, 1);
    return s;
}

static int wait_done(const sly_spi_t* bus) {
    for (uint32_t n = 0; n < SLY_SPI_NOR_POLLS; n++) {
        uint8_t s = status(bus);
        if (s == 0xFF) return SLY_E_IO;             // nobody drives the line: the chip is gone
        if (!(s & SR_WIP)) return SLY_OK;
        if (n % 1024 == 0) feed();
    }
    return SLY_E_TIMEOUT;
}

static bool read_id(const sly_spi_t* bus, uint8_t out[3]) {
    const uint8_t c = CMD_RDID;
    cmd(bus, &c, 1, NULL, out, 3);
    return !(out[0] == 0xFF && out[1] == 0xFF) && !(out[0] == 0 && out[1] == 0);
}

/* the chip is there, the one from before, and has nothing left to do */
static int ready(const sly_spi_nor_t* chip) {
    const sly_spi_t* bus = chip->bus;
    uint8_t now[3];
    if ((id[0] | id[1] | id[2]) && read_id(bus, now) && now[0] == id[0] && now[1] == id[1] && now[2] == id[2]) return SLY_OK;
    // not yet, or not any more: from the start
    id[0] = id[1] = id[2] = 0;
    bus->open();
    cmd1(bus, CMD_WAKE);
    for (volatile int i = 0; i < 5000; i++) {}      // tRES1: 30 us or so
    if (status(bus) == 0xFF) return SLY_E_IO;
    int rc = wait_done(bus);                        // an erase or write from before the reset (a chip ignores the rest until then)
    if (rc != SLY_OK) return rc;
    cmd1(bus, CMD_RSTEN);                           // modes an app may have left it in
    cmd1(bus, CMD_RST);
    for (volatile int i = 0; i < 5000; i++) {}      // tRST: 30 us
    if (!read_id(bus, now)) return SLY_E_IO;
    id[0] = now[0]; id[1] = now[1]; id[2] = now[2];
    return SLY_OK;
}

static bool in_chip(const sly_spi_nor_t* chip, uint32_t off, size_t len) { return off <= chip->size && len <= chip->size - off; }

static void head(uint8_t c[4], uint8_t op, uint32_t off) {
    c[0] = op;
    c[1] = (uint8_t)(off >> 16);
    c[2] = (uint8_t)(off >> 8);
    c[3] = (uint8_t)off;
}

static void fetch(const sly_spi_t* bus, uint32_t off, uint8_t* buf, size_t len) {
    uint8_t c[4];
    head(c, CMD_READ, off);
    cmd(bus, c, sizeof c, NULL, buf, len);
}

int sly_spi_nor_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len) {
    const sly_spi_nor_t* chip = f->priv;
    if (!in_chip(chip, off, len)) return SLY_E_BADARG;
    int rc = ready(chip);
    if (rc != SLY_OK) return SLY_E_IO;
    for (size_t done = 0; done < len; done += 4096) {       // (a big one takes seconds: a RAM image)
        fetch(chip->bus, off + (uint32_t)done, (uint8_t*)buf + done, len - done < 4096 ? len - done : 4096);
        feed();
    }
    // all ones may be an empty chip, or one that went away in between
    return ready(chip) == SLY_OK ? SLY_OK : SLY_E_IO;
}

/* the write enable latch, or it is protected (WP# held low, or the block protection bits) */
static int enable(const sly_spi_t* bus) {
    cmd1(bus, CMD_WREN);
    return (status(bus) & (SR_WEL | SR_WIP)) == SR_WEL ? SLY_OK : SLY_E_IO;
}

/* some chips come with their blocks protected; the other status bits (quad enable) stay as they are */
static int unprotect(const sly_spi_t* bus) {
    uint8_t s = status(bus);
    if (!(s & SR_BP)) return SLY_OK;
    if (enable(bus) != SLY_OK) return SLY_E_IO;
    const uint8_t c[2] = { CMD_WRSR, (uint8_t)(s & ~(SR_BP | SR_WEL | SR_WIP)) };
    cmd(bus, c, 2, NULL, NULL, 0);
    int rc = wait_done(bus);
    return rc == SLY_OK && (status(bus) & SR_BP) ? SLY_E_IO : rc;
}

int sly_spi_nor_erase(const sly_flash_t* f, uint32_t off, size_t len) {
    const sly_spi_nor_t* chip = f->priv;
    const sly_spi_t* bus = chip->bus;
    if (!in_chip(chip, off, len) || off % SECTOR || len % SECTOR) return SLY_E_BADARG;
    int rc = ready(chip);
    if (rc == SLY_OK) rc = unprotect(bus);
    for (uint32_t at = off, end = off + (uint32_t)len; rc == SLY_OK && at < end;) {
        bool big = at % BLOCK == 0 && end - at >= BLOCK;
        uint32_t n = big ? BLOCK : SECTOR;
        if ((rc = enable(bus)) != SLY_OK) break;
        uint8_t c[4], b[64];
        head(c, big ? CMD_BE : CMD_SE, at);
        cmd(bus, c, sizeof c, NULL, NULL, 0);
        rc = wait_done(bus);
        for (uint32_t i = 0; rc == SLY_OK && i < n; i += sizeof b) {
            fetch(bus, at + i, b, sizeof b);
            for (unsigned k = 0; k < sizeof b; k++)
                if (b[k] != 0xFF) rc = SLY_E_IO;
            if (i % 4096 == 0) feed();
        }
        at += n;
    }
    if (rc == SLY_OK && ready(chip) != SLY_OK) rc = SLY_E_IO;     // blank, or gone?
    return rc;
}

int sly_spi_nor_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len) {
    const sly_spi_nor_t* chip = f->priv;
    const sly_spi_t* bus = chip->bus;
    if (!in_chip(chip, off, len)) return SLY_E_BADARG;
    int rc = ready(chip);
    if (rc == SLY_OK) rc = unprotect(bus);
    const uint8_t* src = buf;
    for (size_t done = 0; rc == SLY_OK && done < len;) {
        uint32_t at = off + (uint32_t)done;
        uint32_t n = PAGE - at % PAGE;              // past the end of its page the chip would wrap to the start
        if (n > len - done) n = (uint32_t)(len - done);
        bool any = false;
        for (uint32_t i = 0; i < n; i++) any |= src[done + i] != 0xFF;
        if (any) {                                  // all ones programs nothing
            if ((rc = enable(bus)) != SLY_OK) break;
            uint8_t c[4], b[64];
            head(c, CMD_PP, at);
            cmd(bus, c, sizeof c, src + done, NULL, n);
            rc = wait_done(bus);
            for (uint32_t i = 0; rc == SLY_OK && i < n; i += sizeof b) {
                uint32_t k = n - i < sizeof b ? n - i : (uint32_t)sizeof b;
                fetch(bus, at + i, b, k);
                for (uint32_t j = 0; j < k; j++)
                    if (src[done + i + j] != 0xFF && b[j] != src[done + i + j]) rc = SLY_E_IO;   // (0xFF: left as it was)
            }
        }
        done += n;
    }
    if (rc == SLY_OK && ready(chip) != SLY_OK) rc = SLY_E_IO;
    return rc;
}
