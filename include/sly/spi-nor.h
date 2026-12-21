/*
 * MimiBoot-Mu - an SPI NOR flash chip (drivers/flash/spi-nor.c) on an SPI bus
 *
 *     static const sly_spi_nor_t chip = { &sly_gpio_spi, 2u << 20 };
 *     static const sly_flash_t spi_flash = SLY_SPI_NOR("spi", &chip);
 *
 * Any chip with the common command set (Winbond W25Q, Macronix MX25, GigaDevice
 * GD25, Puya P25Q, ...) up to 16 MB, 4 KB sectors, 256-byte pages, in plain
 * one-bit SPI mode 0.
 */
#ifndef SLY_SPI_NOR_H
#define SLY_SPI_NOR_H

#include "sly/platform.h"

typedef struct sly_spi {
    void (*open)(void);                 /* pins and clocks; called again whenever the chip has to be looked for */
    void (*select)(bool on);            /* chip select (on: low) */
    /* n bytes both ways, MSB first: tx NULL sends 0xFF, rx NULL drops what comes in */
    void (*xfer)(const uint8_t* tx, uint8_t* rx, size_t n);
    void (*speed)(bool fast);           /* slow: at most 400 kHz (an SD card until it is up); NULL: one speed */
    void (*close)(void);                /* its pins back as reset leaves them */
} sly_spi_t;

typedef struct {
    const sly_spi_t* bus;
    uint32_t size;                      /* bytes, at most 16 MB */
} sly_spi_nor_t;

int sly_spi_nor_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len);
int sly_spi_nor_erase(const sly_flash_t* f, uint32_t off, size_t len);
int sly_spi_nor_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len);

#define SLY_SPI_NOR(nm, chip) \
    { .name = (nm), .read = sly_spi_nor_read, .erase = sly_spi_nor_erase, .program = sly_spi_nor_program, \
      .xip_base = SLY_NO_XIP, .priv = (chip) }

/* buses on pins the build names (drivers/spi/gpio-spi.c): the external flash's, the SD card's */
extern const sly_spi_t sly_gpio_spi, sly_card_spi;

#endif
