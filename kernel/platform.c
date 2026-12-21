/*
 * MimiBoot-Mu - the platform's flash read, and device classes with no device behind them
 *
 * A platform points every class at something. One without a console or a
 * watchdog points at these: every operation is NULL, and the kernel checks
 * each operation before calling it.
 */
#include "sly/kernel.h"

const sly_console_t sly_console_none;
const sly_watchdog_t sly_watchdog_none;

int sly_flash_read(const sly_platform_t* p, uint32_t off, void* buf, size_t len) {
    int rc = SLY_E_IO;
    for (int i = 0; i < SLY_READ_TRIES && rc == SLY_E_IO; i++) rc = p->flash->read(p->flash, off, buf, len);
    return rc;
}
