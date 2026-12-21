/*
 * MimiBoot-Mu - an update from a file on a card
 *
 * The file is an image as mbtool or imgtool makes it. It is shown to the image
 * code as a flash device with one slot in it, so the same functions that check a
 * slot check the file: every format, signatures, LMS. An encrypted image is
 * decrypted as it is read, so what they see (and what gets copied) is what a slot
 * would hold.
 *
 * All of the file is checked before the slot is touched. A damaged file, or one
 * for another board, costs nothing: no slot is lost to it and no flash is worn
 * by trying it again at every power-up. Then it is copied, page 0 last, and
 * checked again where it landed. A power cut before that leaves an empty slot,
 * and the card still has the file.
 *
 * At power-up a file is installed only if it is newer than what the board has, and
 * not in a slot already. An update that was tried and rolled back stays in its
 * slot, marked bad, so it isn't tried again either. A person asking for it (menu,
 * console) gets it whatever its version. The rollback floor holds for both.
 */
#include "sly/block.h"
#include "sly/kernel.h"
#include <string.h>

typedef struct { sly_fat_t fs; sly_fat_file_t file; bool enc; } card_t;
static const uint8_t zero_nonce[16];

static int file_read(const sly_flash_t* f, uint32_t off, void* buf, size_t len) {
    card_t* c = (card_t*)(uintptr_t)f->priv;
    int rc = sly_fat_read(&c->fs, &c->file, off, buf, len);
    if (rc != SLY_OK) return rc;
#if CONFIG_ENCRYPTED_IMAGES
    if (c->enc && off + len > SLY_IMG_PAYLOAD_OFF) {        // (never across the edge: the header sector is read on its own)
        if (off < SLY_IMG_PAYLOAD_OFF) return SLY_E_BADARG;
        sly_aes_ctr(&sly_upload_key, zero_nonce, off - SLY_IMG_PAYLOAD_OFF, buf, len);
    }
#else
    (void)zero_nonce;
#endif
    return SLY_OK;
}

#if CONFIG_ENCRYPTED_IMAGES
// The image's key, from the envelope in its header sector
static int open_envelope(const sly_platform_t* p, card_t* c) {
    uint8_t env[SLY_ENC_ENV_MAX];
    uint32_t at = SLY_IMG_HDR_SIZE;
    while (p->trust->enc_key && at + 4 <= SLY_IMG_PAYLOAD_OFF) {
        if (sly_fat_read(&c->fs, &c->file, at, env, 4) != SLY_OK || env[0] == 0xFF || env[1]) break;
        uint32_t n = 4u + env[2] + ((uint32_t)env[3] << 8);
        if (n > SLY_IMG_PAYLOAD_OFF - at) break;
        if (env[0] == SLY_ENC_TLV_X25519) {
            if (n > sizeof env || sly_fat_read(&c->fs, &c->file, at, env, n) != SLY_OK) break;
            return sly_enc_unwrap(&sly_upload_key, env, n, p->trust->enc_key);
        }
        at += n;
    }
    return SLY_E_UNSUPP;
}
#endif

static void version_text(uint32_t v, char out[16]) {
    uint32_t part[3] = { v >> 24, (v >> 16) & 0xFF, v & 0xFFFF };
    char* o = out;
    for (int i = 0; i < 3; i++) {
        char d[5];
        int n = 0;
        do { d[n++] = (char)('0' + part[i] % 10); part[i] /= 10; } while (part[i]);
        while (n) *o++ = d[--n];
        *o++ = i < 2 ? '.' : 0;
    }
}

// What there is to say against putting this image in `slot` (NULL: nothing)
static const char* refuse(const sly_platform_t* p, const sly_bcl_t* log, const sly_slot_info_t* in, uint32_t size, int slot, int how) {
    const sly_image_hdr_t* h = &in->hdr;
    uint32_t floor[SLY_FLOOR_COUNT];
    sly_floor_get(p, floor);
    if (strncmp(h->target, p->target, sizeof(h->target))) return "for another board";
    if (h->flags & SLY_IMG_F_STAGE1) return "a bootloader stage, not an image";
    if (slot < 0 || !sly_slot_is_app(p, slot)) return "no slot for it";
    bool golden = sly_slot_role(p, slot) == SLY_ROLE_GOLDEN;
    if (!golden && (h->flags & SLY_IMG_F_GOLDEN)) return "a recovery image: 'card install g force'";
    if (size > p->layout->slot[slot].size ||
        (in->fmt == SLY_FMT_NATIVE && sly_image_check_header(p, h, p->layout->slot[slot].size) != SLY_OK)) return "too big for the slot";
    if (CONFIG_ANTI_ROLLBACK && sly_slot_role(p, slot) == SLY_ROLE_AB &&
        (h->security_version < log->cur.min_security || h->security_version < floor[SLY_FLOOR_SECURITY])) return "older than the rollback floor allows";
    if (golden && sly_golden_too_old(p, &log->cur, sly_image_id(h), h->version)) return "not newer than the recovery image here";
    if (how != SLY_CARD_NEWER) return NULL;
    static sly_slot_info_t here;
    for (int i = 0; i < p->layout->n_slots; i++) {
        if (!sly_slot_is_app(p, i)) continue;
        int rc = sly_image_read_header(p, i, &here);
        if (rc == SLY_E_IO) return "can't read the slots";      // it may be in there already
        if (rc != SLY_OK) continue;
        const sly_slot_rec_t* s = &log->cur.slot[i];
        bool same = sly_image_id(&here.hdr) == sly_image_id(h);
        if (same) return s->state == SLY_ST_BAD ? "tried before, and it was bad" : "installed already";
        if (sly_slot_role(p, i) == SLY_ROLE_AB && !(s->state == SLY_ST_BAD && s->image_id == sly_image_id(&here.hdr)) &&
            h->version <= here.hdr.version) return "not newer than what is installed";
    }
    return NULL;
}

// The checked file into the slot, page 0 last
static int copy(const sly_platform_t* q, const sly_platform_t* p, int slot, uint32_t size, sly_slot_info_t* in) {
    uint32_t to = p->layout->slot[slot].offset;
    uint8_t buf[256], first[256];
    bool native = in->fmt == SLY_FMT_NATIVE;
    if (native) memcpy(first, &in->hdr, sizeof first);          // the header that was checked, not what the card says now
    else if (sly_flash_read(q, 0, first, sizeof first) != SLY_OK) return SLY_E_IO;
    if (sly_slot_erase(p, slot, size > SLY_IMG_PAYLOAD_OFF ? size - SLY_IMG_PAYLOAD_OFF : 0) != SLY_OK) return SLY_E_IO;
    // a native header sector holds nothing else a slot needs but an LMS signature
    uint32_t at = native && !(in->hdr.flags & SLY_IMG_F_LMS) ? SLY_IMG_PAYLOAD_OFF : sizeof buf;
    for (; at < size; at += sizeof buf) {
        uint32_t n = size - at < sizeof buf ? size - at : (uint32_t)sizeof buf;
        memset(buf, 0xFF, sizeof buf);
        if (sly_flash_read(q, at, buf, n) != SLY_OK || sly_flash_program(p, to + at, buf, sizeof buf) != SLY_OK) return SLY_E_IO;
        sly_wdt_feed(p);
    }
    return sly_flash_program(p, to, first, sizeof first);
}

// The file as a board with one slot, and what is in it
typedef struct { sly_platform_t p; sly_flash_t dev; sly_layout_t layout; } file_board_t;
static bool file_image(const sly_platform_t* p, card_t* c, file_board_t* q, sly_slot_info_t* in) {
    q->p = *p;
    q->dev = (sly_flash_t){ .name = "card", .read = file_read, .xip_base = SLY_NO_XIP, .priv = c };
    q->layout = *p->layout;
    q->layout.n_slots = 1;
    q->layout.slot[0] = (sly_slot_def_t){ 0, c->file.size, SLY_ROLE_AUX, "card" };
    q->p.layout = &q->layout;
    q->p.flash = &q->dev;
    return sly_image_read_header(&q->p, 0, in) == SLY_OK && in->fmt != SLY_FMT_RAW;      // (raw: no hash to check it with)
}

static file_board_t board;
static sly_slot_info_t in;

static int from_file(const sly_platform_t* p, sly_bcl_t* log, card_t* c, const char* file, int slot, int how) {
    const sly_platform_t* q = &board.p;
    uint32_t size = c->file.size;
    if (!file_image(p, c, &board, &in)) {
        sly_printf(p, "card: %s isn't an image\n", file);
        return SLY_E_CORRUPT;
    }
    if (in.fmt == SLY_FMT_NATIVE) size = in.hdr.payload_offset + in.hdr.payload_size;
    if (slot < 0) slot = sly_update_slot(p, log);
    char v[16];
    version_text(in.hdr.version, v);
    const char* no = refuse(p, log, &in, size, slot, how);
    sly_printf(p, "card: %s: %.32s %s%s%s\n", file, in.hdr.name, v, no ? ": " : "", no ? no : "");
    if (no || how == SLY_CARD_LOOK) return no ? SLY_E_REFUSED : SLY_E_BADARG;
    if (in.fmt == SLY_FMT_NATIVE && (in.hdr.flags & SLY_IMG_F_ENCRYPTED)) {
#if CONFIG_ENCRYPTED_IMAGES
        c->enc = open_envelope(p, c) == SLY_OK;
#endif
        if (!c->enc) { sly_printf(p, "card: encrypted, and not for this board's key\n"); return SLY_E_UNSUPP; }
    }
    sly_printf(p, "card: checking it...\n");
    int rc = sly_image_check_sig(q, &in);
    if (rc == SLY_OK) rc = sly_image_verify(q, 0, &in);
    if (rc != SLY_OK) {
        sly_printf(p, "card: %s, nothing installed\n", rc == SLY_E_SIGNATURE ? "not signed with a key this board trusts"
                                                     : rc == SLY_E_IO ? "read error" : "damaged");
        return rc;
    }
    sly_printf(p, "card: installing it in slot %s...\n", sly_slot_name(p, slot));
    rc = copy(q, p, slot, size, &in);
    // what landed (here, not in copy(): a signature check takes most of the stack there is)
    if (rc == SLY_OK && (sly_image_read_header(p, slot, &in) != SLY_OK || sly_image_check_sig(p, &in) != SLY_OK ||
                         sly_image_verify(p, slot, &in) != SLY_OK)) rc = SLY_E_CORRUPT;
    if (rc != SLY_OK) sly_flash_erase(p, p->layout->slot[slot].offset, p->layout->sector_size);     // empty, not half an image
    sly_printf(p, rc == SLY_OK ? "card: installed\n" : "card: failed, slot %s is empty now\n", sly_slot_name(p, slot));
    if (rc == SLY_OK) {
        // a new image to the next decision, which tries it first: also one that went bad here before, or an
        // older one still confirmed in this slot (someone who asks for that wants to see it run)
        sly_bcl_rec_t r = log->cur;
        memset(&r.slot[slot], 0, sizeof(r.slot[slot]));
        sly_bcl_commit(log, &r);
    }
    return rc;
}

// Every image in the card's top folder
static int list(const sly_platform_t* p, card_t* c) {
    static sly_fat_dir_t d;
    int rc, n = 0;
    sly_fat_dir(&c->fs, &d);
    while ((rc = sly_fat_next(&c->fs, &d, &c->file)) == SLY_OK) {
        if (!file_image(p, c, &board, &in)) continue;
        char v[16];
        version_text(in.hdr.version, v);
        bool ours = !strncmp(in.hdr.target, p->target, sizeof(in.hdr.target));
        sly_printf(p, "  %-24s %.32s %s%s\n", d.name, in.hdr.name, v, ours ? "" : "  (another board's)");
        n++;
    }
    if (!n) sly_printf(p, "card: no images in its top folder\n");
    return rc == SLY_E_BADARG ? SLY_OK : rc;
}

int sly_card_update(const sly_platform_t* p, sly_bcl_t* log, const char* file, int slot, int how) {
    static card_t c;
    if (!p->card) return SLY_E_UNSUPP;
    memset(&c, 0, sizeof(c));
    if (!file) file = SLY_CARD_FILE;
    bool ask = how != SLY_CARD_NEWER;                           // at power-up, no card or no file is nothing to talk about
    int rc = p->card->open(p->card);
    if (rc != SLY_OK) {
        if (ask) sly_printf(p, rc == SLY_E_TIMEOUT ? "card: none there\n" : "card: not one this can read\n");
    } else if ((rc = sly_fat_mount(&c.fs, p->card)) != SLY_OK) {
        if (ask) sly_printf(p, rc == SLY_E_IO ? "card: read error\n" : "card: no FAT16 / FAT32 on it (exFAT? format it as FAT32)\n");
    } else if (how == SLY_CARD_LIST) {
        rc = list(p, &c);
    } else if ((rc = sly_fat_open(&c.fs, file, &c.file)) != SLY_OK) {
        if (ask) sly_printf(p, rc == SLY_E_IO ? "card: read error\n" : "card: no %s in its top folder\n", file);
    } else {
        rc = from_file(p, log, &c, file, slot, how);
    }
    sly_aes_clear(&sly_upload_key);
    p->card->close(p->card);
    return rc;
}
