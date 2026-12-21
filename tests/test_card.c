/*
 * Host test: updates from a card (kernel/card.c, fs/fat.c) on the simulated board.
 * tests/test_card.py makes real FAT images with mkfs.fat and mtools and runs:
 *
 *   test_card <card image> <scenario> [other image]
 *
 * A scenario that takes a list of failures or power cuts runs through all of them.
 */
#include "tests/sim_port.h"
#include "client/sly_client.h"
#include "sly/block.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE* card_file;
static uint32_t card_reads, card_fail_at, card_fail_n, card_sectors;
static bool card_open_ok = true, card_in_use;

static int c_open(const sly_block_t* b) { (void)b; card_in_use = card_open_ok; return card_open_ok ? SLY_OK : SLY_E_TIMEOUT; }
static void c_close(const sly_block_t* b) { (void)b; card_in_use = false; }
static int c_read(const sly_block_t* b, uint32_t lba, uint8_t out[SLY_BLOCK_SIZE]) {
    (void)b;
    card_reads++;
    if (card_fail_at && card_reads >= card_fail_at && card_reads < card_fail_at + card_fail_n) return SLY_E_IO;
    if (!card_in_use || lba >= card_sectors) return SLY_E_IO;
    if (fseek(card_file, (long)lba * 512, SEEK_SET) || fread(out, 1, 512, card_file) != 512) return SLY_E_IO;
    return SLY_OK;
}
static const sly_block_t card = { "image", c_open, c_read, c_close, NULL };

static int checks, fails;
#define CHECK(x, ...) do { checks++; if (!(x)) { fails++; printf("  FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void insert(const char* path) {
    if (card_file) fclose(card_file);
    card_file = fopen(path, "rb");
    if (!card_file) { printf("%s: can't open\n", path); exit(2); }
    fseek(card_file, 0, SEEK_END);
    card_sectors = (uint32_t)(ftell(card_file) / 512);
    card_open_ok = true;
}

static sly_bcl_rec_t log_now(void) { sly_bcl_t b; sly_bcl_load(&b, &sim_port); return b.cur; }
static int boot(void) { sim_outcome_t o = sim_power_on(); return o == SIM_BOOTED ? sim.booted_slot : -(int)o; }
static bool name_is(int slot, const char* name) {
    sly_slot_info_t in;
    return sly_image_read_header(&sim_port, slot, &in) == SLY_OK && !strncmp(in.hdr.name, name, 32);
}
static void confirm_fn(void* x) { (void)x; sly_client_init(&sim_port); sly_client_confirm(); }
static void confirm(void) { sim.self_slot = sim.booted_slot; sim_guard(confirm_fn, NULL); }

static bool run;
static const char* force_file;
static int force_rc, force_slot;
static void force_fn(void* x) { (void)x; sly_bcl_t b; sly_bcl_load(&b, &sim_port); force_rc = sly_card_update(&sim_port, &b, force_file, force_slot, SLY_CARD_FORCE); }
static int force(int slot) { force_slot = slot; force_rc = 99; sim_guard(force_fn, NULL); return force_rc; }

static void board(void) { sim_reset(); sim_port.card = &card; }
static uint8_t was[SIM_FLASH_SIZE];

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const char *what = argv[2], *other = argc > 3 ? argv[3] : NULL;
    insert(argv[1]);
    board();
#if CONFIG_RUN_SLOT
    if (!strncmp(what, "run-", 4)) { sim_run_slot_mode(true); what += 4; run = true; }  /* the slots on another chip */
#endif
    if (!strcmp(what, "installs")) {            /* an empty board and a card: the image is installed and runs */
        CHECK(boot() == SLY_SLOT_A && name_is(SLY_SLOT_A, "card"), "installed and booted (%d)", sim.booted_slot);
        uint32_t er = sim.erases;
        confirm();
        CHECK(boot() == SLY_SLOT_A && sim.erases == er, "card still in: not installed again");
        CHECK(!card_in_use, "the card is let go before the image starts");
        CHECK(strstr(sim.out, "installed already"), "and it says why");
    } else if (!strcmp(what, "nothing")) {      /* no such file, not FAT, ...: the board doesn't care */
        CHECK(boot() == -(int)SIM_ROM || sim.outcome != SIM_BOOTED, "nothing installed");
        CHECK(sim.erases == 0, "no slot touched");
        CHECK(!strstr(sim.out, "card:"), "and nothing said at power-up");
        CHECK(force(-1) != SLY_OK && strstr(sim.out, "card: "), "asked, it says what is wrong");
        printf("    says: %s", strstr(sim.out, "card: ") ? strstr(sim.out, "card: ") : "(nothing)\n");
    } else if (!strcmp(what, "refused")) {      /* a file that must not be installed: said so, no slot touched */
        CHECK(force(-1) != SLY_OK, "refused (%d)", force_rc);
        CHECK(sim.erases == 0 && sim.programs == 0, "before anything was erased");
        boot();
        CHECK(sim.erases == 0 && sim.outcome != SIM_BOOTED, "nor at power-up");
        printf("    says: %s", strstr(sim.out, "card: ") ? strstr(sim.out, "card: ") : "(nothing)\n");
    } else if (!strcmp(what, "signed")) {       /* signatures required: this one is ours */
        sim_trust.require_signature = true;
        CHECK(boot() == SLY_SLOT_A && name_is(SLY_SLOT_A, "card"), "signed with our key: installed");
    } else if (!strcmp(what, "unsigned")) {
        sim_trust.require_signature = true;
        CHECK(force(-1) == SLY_E_SIGNATURE && sim.erases == 0, "signatures required: refused before the erase (%d)", force_rc);
    } else if (!strcmp(what, "encrypted")) {    /* for this board's key: a slot holds it decrypted */
        CHECK(force(-1) == SLY_E_UNSUPP && sim.erases == 0, "no key on this board: refused (%d)", force_rc);
        static uint8_t dev[32];
        sly_sha256_t s;
        sly_sha256_init(&s);
        sly_sha256_update(&s, "MimiBoot test encryption key", 28);
        sly_sha256_final(&s, dev);
        sim_trust.enc_key = dev;
        CHECK(boot() == SLY_SLOT_A && name_is(SLY_SLOT_A, "card"), "decrypted, installed and booted (%d)", sim.booted_slot);
        for (unsigned i = 0; i < sizeof sly_upload_key; i++) if (((uint8_t*)&sly_upload_key)[i]) { CHECK(false, "the image's key is still in RAM"); break; }
#if CONFIG_IMG_MCUBOOT
    } else if (!strcmp(what, "zephyr")) {       /* an image signed with imgtool */
        sly_slot_info_t in;
        CHECK(boot() == SLY_SLOT_A && sly_image_read_header(&sim_port, SLY_SLOT_A, &in) == SLY_OK && in.fmt == SLY_FMT_MCUBOOT &&
              in.hdr.version == SLY_VERSION(1, 2, 3), "installed and booted (%d)", sim.booted_slot);
        uint32_t er = sim.erases;
        boot();
        CHECK(sim.erases == er, "once");
#endif
    } else if (!strcmp(what, "updates")) {      /* `other` runs first, then this card comes in */
        insert(other);
        CHECK(boot() == SLY_SLOT_A, "the first one runs from a");
        confirm();
        insert(argv[1]);
        CHECK(boot() == SLY_SLOT_B && sim.booted_hdr.version > SLY_VERSION(1, 0, 0), "a newer one goes to b, and is tried");
        for (int i = 1; i < CONFIG_TRIES; i++) boot();
        uint32_t er = sim.erases;
        CHECK(boot() == SLY_SLOT_A, "never confirmed: rolled back");
        if (run) er = sim.erases;               /* (that copied it back into the run slot) */
        CHECK(boot() == SLY_SLOT_A && sim.erases == er, "and not installed again, though the card is still in");
        CHECK(strstr(sim.out, "it was bad"), "it says why");
        CHECK(force(-1) == SLY_OK && boot() == SLY_SLOT_B, "asked for by hand: another chance");
        confirm();
        insert(other);
        er = sim.erases;
        CHECK(boot() == SLY_SLOT_B && sim.erases == er, "the older card: not a downgrade");
        CHECK(force(-1) == SLY_OK && boot() == SLY_SLOT_A, "unless asked for");
    } else if (!strcmp(what, "golden")) {       /* the recovery image is only ever replaced by a newer one */
        force_file = "golden1.mimg";
        CHECK(force(SLY_SLOT_GOLDEN) == SLY_OK, "a first one is installed");
        CHECK(boot() == SLY_SLOT_GOLDEN, "and boots, with nothing else there (%d)", sim.booted_slot);
        static const char* const old[] = { "golden0.mimg", "golden1b.mimg" };
        for (int i = 0; i < 2; i++) {
            uint32_t er = sim.erases;
            force_file = old[i];
            CHECK(force(SLY_SLOT_GOLDEN) != SLY_OK && sim.erases == er, "%s: older, or another build of the same version: refused before the erase", old[i]);
            CHECK(boot() == SLY_SLOT_GOLDEN && sim.booted_hdr.version == SLY_VERSION(1, 0, 0), "the good one still boots");
        }
        force_file = "golden2.mimg";
        CHECK(force(SLY_SLOT_GOLDEN) == SLY_OK && boot() == SLY_SLOT_GOLDEN && sim.booted_hdr.version == SLY_VERSION(2, 0, 0), "a newer one replaces it");
    } else if (!strcmp(what, "console")) {      /* `other` runs; the menu's key, and the command */
        insert(other);
        boot();
        confirm();
        sim_port.card = NULL;                   /* (so that power-up doesn't install it first) */
        boot();
        insert(argv[1]);
        static const struct { const char *keys, *says; int slot; } t[] = {
            { "i", "installed", SLY_SLOT_B }, { "ccard\rexit\r", "card 1.1.0", SLY_SLOT_B },
            { "ccard install g\rexit\r", "card install g force", SLY_SLOT_B }, { "ccard install zz\rexit\r", "no zz in its top folder", SLY_SLOT_B },
            { "ccard install zz yy\rexit\r", "card install [file] [slot]", SLY_SLOT_B },
            { "ccard\rexit\r", "another.mimg", SLY_SLOT_B }, { "ccard\rexit\r", "OTHERB~1.MIM", SLY_SLOT_B }, { "ccard\rexit\r", "(another board's)", SLY_SLOT_B },
            { "ccard install Another.mimg a\rexit\r", "installed", SLY_SLOT_A }, { "ccard install OTHERB~1.MIM\rexit\r", "for another board", SLY_SLOT_A },
            { "ccard install b\rexit\r", "installed", SLY_SLOT_B } };
        for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
            sim_port.card = &card;
            sim.console = sim.button = true;
            sim_input(t[i].keys, strlen(t[i].keys));
            int got = boot();
            sim.console = sim.button = false;
            CHECK(got == t[i].slot && strstr(sim.out, t[i].says), "'%s' -> boots %d, wants %d and \"%s\"", t[i].keys, got, t[i].slot, t[i].says);
            confirm();
        }
    } else if (!strcmp(what, "cuts")) {         /* the power fails at every write of an install, over a running image */
        insert(other);
        boot();
        confirm();
        boot();
        insert(argv[1]);
        memcpy(was, sim_flash, sizeof was);
        sim_t start = sim;
        uint32_t n = 1;
        for (;; n++) {
            memcpy(sim_flash, was, sizeof was);
            sim = start;
            sim.ops = 0;
            sim.cut_at = n;
            if (sim_power_on() != SIM_POWERCUT) break;
            sim.cut_at = 0;
            int got = boot();
            CHECK(got == SLY_SLOT_B && name_is(SLY_SLOT_B, "card") && log_now().slot[SLY_SLOT_A].state == SLY_ST_GOOD,
                  "cut at write %u: installed at the next power-up (%d)", (unsigned)n, got);
            if (got != SLY_SLOT_B) break;
        }
        CHECK(n > 20 && !sim.ran_garbage, "%u cuts", (unsigned)n - 1);
        /* the same without the card the second time: the old image is untouched */
        for (uint32_t k = 1; k < n; k += 7) {
            memcpy(sim_flash, was, sizeof was);
            sim = start;
            sim.ops = 0;
            sim.cut_at = k;
            card_open_ok = true;
            sim_power_on();
            sim.cut_at = 0;
            card_open_ok = false;
            int want = name_is(SLY_SLOT_B, "card") ? SLY_SLOT_B : SLY_SLOT_A;      /* all of it was in, or not */
            int got = boot();
            CHECK(got == want, "cut at write %u and the card pulled: boots %d, wants %d", (unsigned)k, got, want);
        }
    } else if (!strcmp(what, "reads")) {        /* one read of the card fails, at every place in turn */
        insert(other);
        boot();
        confirm();
        boot();
        insert(argv[1]);
        memcpy(was, sim_flash, sizeof was);
        sim_t start = sim;
        uint32_t n = 1;
        for (;; n++) {
            memcpy(sim_flash, was, sizeof was);
            sim = start;
            card_reads = 0;
            card_fail_at = n;
            card_fail_n = 1000000;              /* the card is dead from there on */
            int first = boot();
            card_fail_at = 0;
            if (card_reads < n) break;
            CHECK(first == SLY_SLOT_A && log_now().slot[SLY_SLOT_A].state == SLY_ST_GOOD, "card dies at read %u: the old image runs (%d)", (unsigned)n, first);
            int then = boot();
            CHECK(then == SLY_SLOT_B && name_is(SLY_SLOT_B, "card"), "... and with a working card, the new one (%d)", then);
            if (first != SLY_SLOT_A || then != SLY_SLOT_B) break;
        }
        CHECK(n > 10, "%u reads", (unsigned)n - 1);
    } else {
        printf("no scenario %s\n", what);
        return 2;
    }
    if (fails) printf("    console:\n%s\n", sim.out);
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
