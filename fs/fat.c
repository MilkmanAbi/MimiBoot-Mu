/*
 * MimiBoot-Mu - FAT16 and FAT32, read-only, files in the root directory
 *
 * A card is something anyone can plug in, so nothing on it is believed: every
 * sector number is made from a cluster number that was checked against the size
 * of the volume, sizes are added up where they can't overflow, and no loop runs
 * longer than the file or the directory can be, whatever the FAT's chains say.
 *
 * One sector is kept (static: RAM is tight, and there is one card).
 */
#include "sly/block.h"
#include <string.h>

#define DIR_MAX_SECTORS 4096u       /* FAT32: a root directory of 64 K entries, the format's limit for a directory */

static uint8_t sec[SLY_BLOCK_SIZE];
static uint32_t sec_lba;
static bool sec_ok;

static uint16_t le16(const uint8_t* b) { return (uint16_t)(b[0] | b[1] << 8); }
static uint32_t le32(const uint8_t* b) { return (uint32_t)le16(b) | (uint32_t)le16(b + 2) << 16; }

static int sector(const sly_block_t* dev, uint32_t lba) {
    if (sec_ok && sec_lba == lba) return SLY_OK;
    sec_ok = false;
    if (dev->read(dev, lba, sec) != SLY_OK) return SLY_E_IO;
    sec_lba = lba;
    sec_ok = true;
    return SLY_OK;
}

// Is there a FAT16 / FAT32 volume at `base`? (its boot sector is in `sec`)
static bool volume(sly_fat_t* fs, uint32_t base) {
    uint32_t per = sec[13], reserved = le16(sec + 14), fats = sec[16], entries = le16(sec + 17);
    uint32_t total = le16(sec + 19) ? le16(sec + 19) : le32(sec + 32);
    uint32_t fat_size = le16(sec + 22) ? le16(sec + 22) : le32(sec + 36);
    if (sec[510] != 0x55 || sec[511] != 0xAA || (sec[0] != 0xEB && sec[0] != 0xE9)) return false;
    if (le16(sec + 11) != SLY_BLOCK_SIZE || !per || (per & (per - 1)) || !reserved || fats < 1 || fats > 2) return false;
    if (total > 0xFFFFFFFFu - base || fat_size > total / fats) return false;
    uint32_t root_sectors = (entries * 32u + SLY_BLOCK_SIZE - 1) / SLY_BLOCK_SIZE;
    uint32_t before = reserved + fats * fat_size;               // (fits: fat_size is at most total / fats, reserved 16 bits)
    if (before < reserved || before > total || root_sectors > total - before) return false;
    before += root_sectors;
    uint32_t clusters = (total - before) / per;
    if (clusters < 4085) return false;                          // FAT12: a floppy
    fs->fat32 = clusters >= 65525;
    // only as many as the FAT has entries for
    uint32_t room = fat_size > 0x01FFFFFFu ? 0xFFFFFFFFu : fat_size * (SLY_BLOCK_SIZE / (fs->fat32 ? 4 : 2));
    if (room < 3 || (fs->fat32 && entries) || (!fs->fat32 && !entries)) return false;
    fs->clusters = clusters < room - 2 ? clusters : room - 2;
    fs->per_cluster = (uint8_t)per;
    fs->fat = base + reserved;
    fs->root = base + reserved + fats * fat_size;
    fs->root_sectors = (uint16_t)root_sectors;
    fs->root_cluster = fs->fat32 ? le32(sec + 44) & 0x0FFFFFFFu : 0;
    fs->data = base + before;
    return true;
}

int sly_fat_mount(sly_fat_t* fs, const sly_block_t* dev) {
    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    sec_ok = false;
    if (sector(dev, 0) != SLY_OK) return SLY_E_IO;
    if (volume(fs, 0)) return SLY_OK;                           // no partition table: a "superfloppy"
    if (sec[510] != 0x55 || sec[511] != 0xAA) return SLY_E_UNSUPP;
    uint32_t start[4];
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = sec + 446 + 16 * i;
        bool fat = e[4] == 0x04 || e[4] == 0x06 || e[4] == 0x0B || e[4] == 0x0C || e[4] == 0x0E;
        start[i] = fat ? le32(e + 8) : 0;
    }
    for (int i = 0; i < 4; i++) {
        if (!start[i]) continue;
        if (sector(dev, start[i]) != SLY_OK) return SLY_E_IO;
        if (volume(fs, start[i])) return SLY_OK;
    }
    return SLY_E_UNSUPP;
}

// The cluster after `c` (0: the chain ends there, or goes somewhere that doesn't exist)
static int next(sly_fat_t* fs, uint32_t c, uint32_t* out) {
    uint32_t per = SLY_BLOCK_SIZE / (fs->fat32 ? 4 : 2);
    *out = 0;
    if (sector(fs->dev, fs->fat + c / per) != SLY_OK) return SLY_E_IO;
    uint32_t v = fs->fat32 ? le32(sec + c % per * 4) & 0x0FFFFFFFu : le16(sec + c % per * 2);
    if (v >= 2 && v - 2 < fs->clusters) *out = v;
    return SLY_OK;
}

// The sector with byte `off` of the file into `sec`
static int seek(sly_fat_t* fs, sly_fat_file_t* f, uint32_t off) {
    uint32_t s = off / SLY_BLOCK_SIZE, want = s / fs->per_cluster;
    if (!f->at || want < f->index) { f->at = f->first; f->index = 0; }
    if (f->at < 2 || f->at - 2 >= fs->clusters) return SLY_E_CORRUPT;
    while (f->index < want) {
        uint32_t n;
        int rc = next(fs, f->at, &n);
        if (rc != SLY_OK) return rc;
        if (!n) return SLY_E_CORRUPT;                           // shorter than its size says
        f->at = n;
        f->index++;
    }
    return sector(fs->dev, fs->data + (f->at - 2) * fs->per_cluster + s % fs->per_cluster);
}

int sly_fat_read(sly_fat_t* fs, sly_fat_file_t* f, uint32_t off, void* buf, size_t n) {
    if (off > f->size || n > f->size - off) return SLY_E_BADARG;
    uint8_t* out = buf;
    while (n) {
        int rc = seek(fs, f, off);
        if (rc != SLY_OK) return rc;
        size_t at = off % SLY_BLOCK_SIZE, k = SLY_BLOCK_SIZE - at < n ? SLY_BLOCK_SIZE - at : n;
        memcpy(out, sec + at, k);
        out += k;
        off += (uint32_t)k;
        n -= k;
    }
    return SLY_OK;
}

/* ---- names ----------------------------------------------------------------------- */
static uint8_t lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c; }

static bool same_name(const char* a, const char* b) {
    while (*a && lower((uint8_t)*a) == lower((uint8_t)*b)) a++, b++;
    return !*a && !*b;
}

// One directory entry of a long name, 13 characters of it (they come last piece first). A name that doesn't
// fit, or has characters that aren't ASCII, is dropped: its short name is still there.
static void long_piece(sly_fat_dir_t* d, const uint8_t* e) {
    static const uint8_t pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    uint8_t seq = e[0] & 0x3F;
    if (e[0] & 0x40) {
        d->left = seq;
        d->sum = e[13];
        memset(d->name, 0, sizeof(d->name));
        d->long_ok = true;
    }
    if (!d->long_ok || !seq || seq != d->left || e[13] != d->sum) { d->long_ok = false; return; }
    d->left--;
    size_t at = (size_t)(seq - 1) * 13;
    for (int i = 0; i < 13; i++, at++) {
        uint32_t c = le16(e + pos[i]);
        if (!c) break;                                          // the end (0xFFFF fills up after it)
        if (at >= sizeof(d->name) - 1 || c < 0x20 || c > 0x7E) { d->long_ok = false; return; }
        d->name[at] = (char)c;
    }
}

static void short_name(const uint8_t* e, char out[13]) {
    int n = 0;
    for (int i = 0; i < 11; i++) {
        if (i == 8 && e[8] != ' ') out[n++] = '.';
        if (e[i] > ' ' && e[i] <= '~') out[n++] = (char)e[i];
    }
    out[n] = 0;
}

static uint8_t short_sum(const uint8_t* e) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)((s >> 1 | s << 7) + e[i]);
    return s;
}

void sly_fat_dir(const sly_fat_t* fs, sly_fat_dir_t* d) {
    memset(d, 0, sizeof(*d));
    d->chain.first = fs->root_cluster;
}

int sly_fat_next(sly_fat_t* fs, sly_fat_dir_t* d, sly_fat_file_t* f) {
    uint32_t end = (fs->fat32 ? DIR_MAX_SECTORS : fs->root_sectors) * (SLY_BLOCK_SIZE / 32);
    d->long_ok = false;
    while (d->at < end) {
        uint32_t s = d->at / (SLY_BLOCK_SIZE / 32);
        int rc = fs->fat32 ? seek(fs, &d->chain, s * SLY_BLOCK_SIZE) : sector(fs->dev, fs->root + s);
        if (rc != SLY_OK) return rc == SLY_E_CORRUPT ? SLY_E_BADARG : rc;       // (a FAT32 directory just ends)
        const uint8_t* e = sec + d->at++ % (SLY_BLOCK_SIZE / 32) * 32;
        if (e[0] == 0) return SLY_E_BADARG;                     // nothing after this one
        if (e[0] == 0xE5) { d->long_ok = false; continue; }     // deleted
        if ((e[11] & 0x3F) == 0x0F) { long_piece(d, e); continue; }
        bool named = d->long_ok && !d->left && d->sum == short_sum(e) && d->name[0];
        d->long_ok = false;
        if (e[11] & 0x18) continue;                             // a directory, or the volume's label
        short_name(e, d->short_name);
        if (!named) memcpy(d->name, d->short_name, sizeof(d->short_name));
        f->first = (fs->fat32 ? (uint32_t)le16(e + 20) << 16 : 0) | le16(e + 26);
        f->size = le32(e + 28);
        f->at = f->index = 0;
        return SLY_OK;
    }
    return SLY_E_BADARG;
}

int sly_fat_open(sly_fat_t* fs, const char* name, sly_fat_file_t* f) {
    sly_fat_dir_t d;
    int rc;
    sly_fat_dir(fs, &d);
    while ((rc = sly_fat_next(fs, &d, f)) == SLY_OK)
        if (same_name(d.name, name) || same_name(d.short_name, name)) return SLY_OK;
    return rc;
}
