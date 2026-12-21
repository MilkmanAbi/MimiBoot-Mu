/*
 * Fuzz target: an SD card is whatever someone plugs in. The input is up to 32
 * sectors and where they are; the rest of the card is zeros. The board looks for an
 * update on it as at power-up (flag bit 0: as if asked; bit 2: lists what is there).
 * Whatever is on the card, the image that was confirmed must stay bootable, and
 * nothing may be installed that doesn't check out.
 */
#include "tests/sim_port.h"
#include "sly/block.h"
#include <stdlib.h>
#include <string.h>

static uint32_t where[32];
static uint8_t what[32][512];
static uint32_t reads;
static int c_open(const sly_block_t* b) { (void)b; return SLY_OK; }
static void c_close(const sly_block_t* b) { (void)b; }
static int c_read(const sly_block_t* b, uint32_t lba, uint8_t out[512]) {
    (void)b;
    if (++reads > 2000000) abort();         // a chain that goes round and round
    memset(out, 0, 512);
    for (int i = 0; i < 32; i++) if (where[i] == lba) { memcpy(out, what[i], 512); break; }
    return SLY_OK;
}
static const sly_block_t card = { "fuzz", c_open, c_read, c_close, NULL };

static int how;
static bool installed;
static void update(void* x) {
    (void)x;
    static sly_bcl_t log;
    sly_bcl_load(&log, &sim_port);
    installed = sly_card_update(&sim_port, &log, NULL, -1, how) == SLY_OK && how != SLY_CARD_LIST;
}

int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n) {
    if (n < 2 + sizeof where) return 0;
    static bool once;
    if (!once) { sim_reset(); once = true; }
    memset(sim_flash + 0x010000, 0xFF, 0x070000 + 0x10000);         // the log, the config, slot a, the start of b
    sim_port.card = &card;
    sim.out_len = 0;
    sim_trust.require_signature = d[1] & 1;
    how = d[0] & 4 ? SLY_CARD_LIST : d[0] & 1 ? SLY_CARD_FORCE : SLY_CARD_NEWER;
    memcpy(where, d + 2, sizeof where);
    size_t left = n - 2 - sizeof where;
    memset(what, 0, sizeof what);
    memcpy(what, d + 2 + sizeof where, left < sizeof what ? left : sizeof what);
    if (d[0] & 2)                                   // the image's header made right, to get past its CRC
        for (int i = 0; i < 32; i++) {
            sly_image_hdr_t h;
            memcpy(&h, what[i], sizeof h);
            if (h.magic != SLY_IMG_MAGIC) continue;
            h.payload_size %= 0x4000;
            sly_image_seal(&h);
            memcpy(what[i], &h, sizeof h);
        }
    reads = 0;
    installed = false;
    sim_guard(update, NULL);
    if (installed) {
        int ok = 0;
        for (int s = 0; s < 2; s++) {
            sly_slot_info_t in;
            ok |= sly_image_read_header(&sim_port, s, &in) == SLY_OK && sly_image_verify(&sim_port, s, &in) == SLY_OK;
        }
        if (!ok) abort();
    }
    sim_trust.require_signature = false;
    return 0;
}
