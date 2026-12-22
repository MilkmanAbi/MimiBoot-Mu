/*
 * MimiBoot-Mu - simulated port for host tests
 */
#ifndef SLYVIXEN_SIM_PORT_H
#define SLYVIXEN_SIM_PORT_H

#include "sly/kernel.h"
#include <setjmp.h>

#define SIM_FLASH_SIZE  (2u << 20)
#define SIM_RAM_BASE    0x20000000u
#define SIM_RAM_SIZE    (512u << 10)
#define SIM_LOADER_RAM  0x20070000u     /* [this, end of RAM) is "the bootloader's own": off limits */

typedef enum {
    SIM_NONE, SIM_BOOTED, SIM_POWERCUT, SIM_REBOOT, SIM_ROM, SIM_CONSOLE_IDLE, SIM_RETURNED,
} sim_outcome_t;

/* how the erase/program the power cut is left (sim.tear) */
enum {
    SIM_TEAR_CLEAN,     /* exactly tear_keep bytes went through, the rest is as it was */
    SIM_TEAR_NOISE,     /* the program unit in flight lands half way, bit by bit (only 1 -> 0, by NOR's rules); a torn erase leaves noise */
    SIM_TEAR_WEAK,      /* as NOISE, and those bits read back differently every time until erased or programmed to 0 */
};

typedef struct {
    jmp_buf* jmp;
    sim_outcome_t outcome;
    // flash accounting / fault injection
    uint32_t ops, cut_at;       /* cut the power at the cut_at-th erase/program (0 = never) */
    uint32_t erases, programs;
    int32_t tear_keep;          /* bytes of the cut erase/program that got through (sim_reset: -1, half of it) */
    uint8_t tear;               /* SIM_TEAR_* (sim_reset: clean) */
    uint8_t tear_unit;          /* the program unit NOISE lands in, bytes (0: 4; 8 with ecc) */
    bool ecc;                   /* like L4/G0/G4: 8-byte units written once per erase, and a torn one fails its ECC:
                                   the port reads it as zeros (drivers/flash/stm32-flash.c) */
    uint32_t seed;              /* the noise's random numbers */
    uint32_t weak_reads, ecc_hits;          /* reads that got a guess / a unit that failed its ECC */
    bool fail_writes;           /* every erase/program returns an error */
    uint32_t read_fail_off, read_fail_len;  /* reads touching this range return an error (a chip that doesn't answer) */
    bool write_once;            /* like ECC flash: programming a page that isn't blank fails */
    bool floor_locked;          /* the protected floor store refuses writes (a chip whose lock blocks the loader too) */
    int fault_slot;             /* what the port's fault note says at the next power-on (-1: none) */
    bool launch_fails;
    uint32_t reads, read_fail_at;           /* the read_fail_at-th read returns an error (0: none), and the next read_fail_n - 1 */
    uint32_t read_fail_n;
    uint32_t write_fail_at;                 /* ... and the write_fail_at-th erase/program (counted in ops): nothing done */
    int launch_fail_slot, launch_rc;        /* starting this slot (+1; 0: none) fails with launch_rc */
    // what happened
    bool ran_garbage;           /* a run slot was started whose copy isn't its image */
    int booted_slot;            /* -1 for a RAM image started from the console */
    bool booted_ram;            /* started from RAM */
    uint8_t booted_arch;        /* the architecture it was started on */
    uint32_t booted_off;
    sly_image_hdr_t booted_hdr;
    uint32_t watchdog_ms;
    // board
    bool button, console;
    int self_slot;
    int stage1_slot;            /* two-stage mode: the copy "running" (port->boot->stage1_slot), -1 none */
    uint32_t reset_cause;       /* what the next power_on reports */
    uint8_t arch;               /* the architecture the "chip" runs the bootloader on */
    bool universal;             /* a bootloader half exists for both architectures */
    int arch_switches;
    uint32_t time_ms;
    // console script / capture
    char in[1 << 20];
    size_t in_len, in_pos;
    char out[1 << 16];
    size_t out_len;
} sim_t;

extern uint8_t sim_flash[SIM_FLASH_SIZE];
extern uint8_t sim_ram[SIM_RAM_SIZE];
extern sim_t sim;
extern sly_platform_t sim_port;             /* tests swap the layout and the store */
extern sly_trust_t sim_trust;               /* ... require_signature, keys */
extern sly_console_t sim_console;
extern sly_watchdog_t sim_wdt;
extern uint32_t sim_wdt_feeds;
extern sly_sys_t sim_sys;
extern sly_boot_t sim_boot;
extern const uint8_t sim_test_secret[32], sim_test_public[32];

void sim_reset(void);
void sim_flash_load(const uint8_t* img);    /* flash = img, nothing torn (a snapshot taken before a cut) */
void sim_lms(const uint8_t* pub, const uint8_t* s1_pub);     /* LMS image / stage-1 keys (NULL: none) */
void sim_two_stage(bool on, const uint8_t s1_public[32]);   /* slots c, d -> s1a, s1b; NULL key: keep */
void sim_run_slot_mode(bool on);  /* CONFIG_RUN_SLOT: slots a, b, g on "another chip", images run from slot 3 (sim_reset: off) */
void sim_store_two(bool on);    /* the protected store as two 2 KB units that compact (sim_reset: one) */
void sim_input(const void* data, size_t len);
sim_outcome_t sim_power_on(void);
sim_outcome_t sim_guard(void (*fn)(void* ctx), void* ctx);

#endif
