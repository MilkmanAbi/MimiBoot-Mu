/*
 * MimiBoot-Mu - several flash chips as one: each operation goes to the chip that
 * has that piece of the address space (include/sly/flash-map.h). One that
 * runs from a chip into the next, or into a gap, is refused: no region does.
 */
#include "sly/flash-map.h"
#include "sly/kernel.h"

static const sly_flash_part_t* part_of(const sly_flash_t* f, uint32_t off, size_t len) {
    const sly_flash_map_t* m = f->priv;
    for (int i = 0; i < m->n; i++) {
        const sly_flash_part_t* p = &m->part[i];
        if (off >= p->base && off - p->base <= p->size && len <= p->size - (off - p->base)) return p;
    }
    return NULL;
}

int sly_flash_map_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len) {
    const sly_flash_part_t* p = part_of(f, off, len);
    return p ? p->dev->read(p->dev, off - p->base, buf, len) : SLY_E_BADARG;
}

int sly_flash_map_erase(const sly_flash_t* f, uint32_t off, size_t len) {
    const sly_flash_part_t* p = part_of(f, off, len);
    return p ? p->dev->erase(p->dev, off - p->base, len) : SLY_E_BADARG;
}

int sly_flash_map_program(const sly_flash_t* f, uint32_t off, const void* buf, size_t len) {
    const sly_flash_part_t* p = part_of(f, off, len);
    return p ? p->dev->program(p->dev, off - p->base, buf, len) : SLY_E_BADARG;
}
