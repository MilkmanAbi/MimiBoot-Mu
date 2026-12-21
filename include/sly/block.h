/*
 * MimiBoot-Mu - block devices, SD cards, and the files on them
 *
 * A block device is read-only here: nothing in the bootloader writes a card.
 */
#ifndef SLY_BLOCK_H
#define SLY_BLOCK_H

#include "sly/platform.h"

#define SLY_BLOCK_SIZE 512u

struct sly_block {
    const char* name;
    /* find the device and get it ready: SLY_E_TIMEOUT if nothing is there, SLY_E_UNSUPP if it isn't one to read */
    int (*open)(const sly_block_t* b);
    int (*read)(const sly_block_t* b, uint32_t lba, uint8_t out[SLY_BLOCK_SIZE]);
    void (*close)(const sly_block_t* b);        /* let go of the pins */
    const void* priv;
};

/* ---- an SD card on an SPI bus (drivers/block/sd-spi.c); priv: its sly_spi_t ---- */
int sly_sd_open(const sly_block_t* b);
int sly_sd_read(const sly_block_t* b, uint32_t lba, uint8_t out[SLY_BLOCK_SIZE]);
void sly_sd_close(const sly_block_t* b);
#define SLY_SD_CARD(nm, bus) { .name = (nm), .open = sly_sd_open, .read = sly_sd_read, .close = sly_sd_close, .priv = (bus) }

/* ---- FAT16 / FAT32, reading files in the root directory (fs/fat.c) --------------- */
typedef struct {
    const sly_block_t* dev;
    uint32_t fat, root, data;           /* first sector of the FAT, the root directory (FAT16), the clusters */
    uint32_t clusters;                  /* how many there are: 2 .. clusters + 1 */
    uint32_t root_cluster;              /* FAT32 */
    uint16_t root_sectors;              /* FAT16 */
    uint8_t per_cluster;                /* sectors */
    bool fat32;
} sly_fat_t;
typedef struct {
    uint32_t first, size;
    uint32_t at, index;                 /* the cluster last read, and which one of the file it is */
} sly_fat_file_t;

#define SLY_FAT_NAME 64
typedef struct {
    sly_fat_file_t chain;               /* FAT32: the root directory's clusters */
    uint32_t at;                        /* the next entry */
    char name[SLY_FAT_NAME];            /* the file's name (its short one, if the long one isn't ASCII or is longer) */
    char short_name[13];
    uint8_t left, sum;                  /* a long name coming in */
    bool long_ok;
} sly_fat_dir_t;

/* the card as a whole, or its first FAT partition; SLY_E_UNSUPP: there is none (exFAT, FAT12, unformatted) */
int sly_fat_mount(sly_fat_t* fs, const sly_block_t* dev);
/* `name` in the root directory, long or 8.3, in any case; SLY_E_BADARG: not there */
int sly_fat_open(sly_fat_t* fs, const char* name, sly_fat_file_t* f);
/* the files in the root directory, one after the other: d->name and *f; SLY_E_BADARG after the last */
void sly_fat_dir(const sly_fat_t* fs, sly_fat_dir_t* d);
int sly_fat_next(sly_fat_t* fs, sly_fat_dir_t* d, sly_fat_file_t* f);
int sly_fat_read(sly_fat_t* fs, sly_fat_file_t* f, uint32_t off, void* buf, size_t n);

#endif
