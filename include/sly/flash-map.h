/*
 * MimiBoot-Mu - several flash chips as one (drivers/flash/flash-map.c)
 *
 * The layout's offsets are in one address space. A map gives each chip a piece
 * of it, as Linux's mtdconcat does, so nothing in the kernel needs to know which
 * chip a slot is on:
 *
 *     static const sly_flash_part_t parts[] = { { 0, SLY_FLASH_SIZE, &internal_flash },
 *                                               { SLY_EXT_BASE, SLY_EXT_SIZE, &spi_flash } };
 *     static const sly_flash_map_t map = { parts, 2 };
 *     static const sly_flash_t flash = SLY_FLASH_MAP("flash", &map, SLY_FLASH_BASE);
 *
 * The first part is the one code runs from: its xip_base is the map's.
 */
#ifndef SLY_FLASH_MAP_H
#define SLY_FLASH_MAP_H

#include "sly/platform.h"

typedef struct { uint32_t base, size; const sly_flash_t* dev; } sly_flash_part_t;
typedef struct { const sly_flash_part_t* part; int n; } sly_flash_map_t;

int sly_flash_map_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len);
int sly_flash_map_erase(const sly_flash_t* f, uint32_t off, size_t len);
int sly_flash_map_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len);

#define SLY_FLASH_MAP(nm, map, xip) \
    { .name = (nm), .read = sly_flash_map_read, .erase = sly_flash_map_erase, .program = sly_flash_map_program, \
      .xip_base = (xip), .priv = (map) }

#endif
