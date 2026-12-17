/* BLProbe stage 4 - EX-word backlight/dim interrupt probe.
 * CASIO EX-word XD-A4800 (DATAPLUS 5) / XD-N4700 (DATAPLUS 7),
 * 528x320, physical keys only. Separate app (APPID BLPRB);
 * does not touch ExMemo or Kohaku, and saves nothing.
 *
 * Mostly read-only. The only things touched are:
 *   - SR.IMASK (set to 0xF except during the timed test, and
 *     restored to the boot value on exit)
 *   - display (lcdc_copy_vram), keypad polling
 *   - RTC read (rtc_get_time)
 *   - interrupt handler table read (same read as libsh4a
 *     get_interrupt, done locally: see read_handler below),
 *     only when the user presses F2
 *   - the syscall entry pointer read at 0x74000000, only
 *     when the user presses F1
 *   - SH7724 INTC register reads (stage 2, F4 only; see
 *     INTC_NOTES.md for addresses/sources)
 *   - stage 3 (F5 only): the single write in this app.
 *     IMR10 bit1 (RTC periodic interrupt PRI) is masked
 *     for a 40 s test at IMASK=0, then unmasked via
 *     IMCR10 on every exit path and verified by reading
 *     IMR10 back. No other register is ever written.
 *   - stage 4 (F6 only): read-only lid-switch hunt.
 *     All PxDR port data registers, INTREQ00 and ICR0
 *     are sampled with the lid open (3 s baseline,
 *     flickering bits excluded), then watched for up
 *     to 60 s while the user closes and reopens the
 *     lid; bits that change are accumulated and shown
 *     with the PxCR pin mode. See INTC_NOTES.md.
 * Startup performs none of these reads: the first build crashed
 * before showing any screen on XD-A4800 (2026-12-17), so
 * both reads are now gated behind keys with a marker
 * screen shown first, to identify which read (if either)
 * is the cause.
 * No interrupt-table writes, no unknown syscall calls
 * (0x31 is SD
 * format!), no unknown I/O reads/writes, no file writes.
 *
 * Background: homebrew dims to brightness 1/5 after ~30 s and
 * does not recover; SR.IMASK=0xF stops both the dimming and
 * auto-power-off (verified on XD-A4800). Stage 1 found the
 * dimming interrupt priority is 8 (IMASK=7 dims, 8/9/11 do
 * not), but lid-close still does not turn the screen off at
 * IMASK=8. Stage 2 (F4) read the INTC priority registers
 * on XD-A4800: the only priority-8 source is RTC
 * (IPRK=8D00), and IMR10=0x15 shows ATI/CUI already
 * masked with only PRI (bit1, periodic) enabled. Stage 3
 * (F5) on XD-A4800: masking PRI stopped the dimming
 * for 40 s at IMASK=0 (IMR10 15->17->15, restored OK)
 * but closing the lid still did not turn the screen
 * off, so lid handling is also under the RTC periodic
 * processing. Stage 4 (F6) therefore looks for the lid
 * switch itself in the GPIO/IRQ input registers, so an
 * app could detect lid-close on its own.
 * Unofficial homebrew. */
#include <graphics/drawing.h>
#include <graphics/color.h>
#include <graphics/lcdc.h>
#include <sh4a/input/keypad.h>
#include <sh4a/rtc.h>
#include <util/bcd.h>
#include <stdint.h>
#include "font16.h"

#define SCREEN_W 528
#define SCREEN_H 320
/* Stock touch-button column overlays the right edge (from about
 * x=470 on XD-A4800); keep all text left of SAFE_RIGHT.
 * CELL 12 x 36 chars from x=12 ends at 444. */
#define SAFE_RIGHT 460
#define CELL 12
#define LINE_H 20
#define TEXT_X 12
#define TEXT_Y 8

#define COL_BLACK create_rgb16(0,0,0)
#define COL_WHITE create_rgb16(255,255,255)
#define COL_AMBER create_rgb16(255,176,64)
#define COL_GRAY  create_rgb16(160,160,160)
#define COL_GREEN create_rgb16(120,255,140)

#define CODE_FIRST 0x40
#define CODE_LAST  0xFE0
#define CODE_STEP  0x20
#define CODE_COUNT (((CODE_LAST - CODE_FIRST) / CODE_STEP) + 1)
#define PAGE_SIZE 12
#define TEST_SECONDS 40

static unsigned long boot_sr;
static unsigned long syscall_entry;
static int syscall_read;          /* F1 done */
static int handler_stage;         /* 0=none, 1=0x400, 2=scanned */
static unsigned long handler_400;
static uint16_t h_code[CODE_COUNT];
static unsigned long h_addr[CODE_COUNT];
static int h_count;
static int test_level;
/* stage 3 RTC mask test result for INFO:
 * 0=not run, 1=restored OK, 2=restore NG, 3=already masked */
static int rtc_test_result;

/* ---- stage 2: SH7724 INTC dump (read-only, F4) ----
 * Addresses/access sizes from SH7724 User's Manual:
 * Hardware Rev.1.00, Section 13, Table 13.2 (see
 * INTC_NOTES.md). INTPRI00 fields: IRQ0..IRQ7 from bit31.
 * IPRA..IPRL fields IPR0n..IPR3n from bit15, source names
 * per Table 13.4. Write-only IMCR0-12 / INTMSKCLR00 are
 * never read (undefined value) nor written. */
static int intc_stage;            /* 0=none, 1=prio, 2=all */
static unsigned long intpri00;
static uint16_t ipr[12];
static uint16_t icr0, icr1, nmifcr;
static uint8_t intreq00, intmsk00, imr[13];
static unsigned long userimsk;
static const char *const ipr_names[12][4] = {
    {"TMU0_0","TMU0_1","TMU0_2","IrDA"},
    {"JPU","LCDC","DMAC1A","BEU2_1"},
    {"TMU1_0","TMU1_1","TMU1_2","SPU"},
    {"-","MMCIF","-","ATAPI"},
    {"DMAC0A","VIOgrp","SCIFA3","VPU5F"},
    {"KEYSC","DMAC0B","USB0/1","CMT"},
    {"SCIF0","SCIF1","SCIF2","VEU3F0"},
    {"MSIOF0","MSIOF1","I2C1","I2C0"},
    {"SCIFA4","ICB","TSIF","2DG/ICB"},
    {"CEU2_1","Ether","FSI","SDHI1"},
    {"RTC","DMAC1B","ICB","SDHI0"},
    {"SCIFA5","-","TPU","2DDMAC"},
};
/* priority-8 source labels, built after each prio read */
static char p8_label[56][20];
static int p8_count;

/* ---- SR.IMASK ---- */
static unsigned long read_sr(void){
    unsigned long sr;
    __asm__ volatile ("stc sr, %0" : "=r"(sr));
    return sr;
}
static void set_imask(int level){
    unsigned long sr = read_sr();
    sr = (sr & ~0xF0UL) | ((unsigned long)(level & 0xF) << 4);
    __asm__ volatile ("ldc %0, sr" :: "r"(sr));
}
static void restore_sr(void){
    __asm__ volatile ("ldc %0, sr" :: "r"(boot_sr));
}

/* ---- tiny string builders (no printf) ---- */
static char *cat_str(char *dst, const char *s){
    while (*s) *dst++ = *s++;
    *dst = 0;
    return dst;
}
static char *cat_num(char *dst, unsigned long v){
    char tmp[12]; int i = 0;
    if (!v) tmp[i++] = '0';
    while (v) { tmp[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i) *dst++ = tmp[--i];
    *dst = 0;
    return dst;
}
static char *cat_hex(char *dst, unsigned long v, int digits){
    static const char hexd[] = "0123456789ABCDEF";
    int i;
    for (i = digits - 1; i >= 0; i--)
        *dst++ = hexd[(v >> (i * 4)) & 0xF];
    *dst = 0;
    return dst;
}

/* ---- drawing (ASCII subset of font16.h: codes 0x20..0x7E
 * are the first entries, verified in the header) ---- */
static void draw_glyph(int x, int y, unsigned char c, uint16_t color){
    int idx, xx, yy;
    const uint8_t *glyph;
    if (c < 0x20 || c > 0x7E) c = '?';
    idx = c - 0x20;
    if (idx >= FONT_COUNT || font_codes[idx] != c) idx = '?' - 0x20;
    glyph = font_data[idx];
    for (yy = 0; yy < 16; yy++) {
        unsigned bits = (glyph[yy*2] << 8) | glyph[yy*2+1];
        for (xx = 0; xx < 16; xx++)
            if (bits & (0x8000 >> xx))
                set_pixel(x + xx, y + yy, color);
    }
}
static void draw_text(int x, int y, const char *s, uint16_t color){
    while (*s && x + CELL <= SAFE_RIGHT) {
        draw_glyph(x, y, (unsigned char)*s, color);
        x += CELL;
        s++;
    }
}
static void clear_screen(void){
    set_pen(COL_BLACK);
    draw_rect(0, 0, SCREEN_W, SCREEN_H);
}
static void present(void){ lcdc_copy_vram(); }
static void line(int n, const char *s, uint16_t color){
    draw_text(TEXT_X, TEXT_Y + n * LINE_H, s, color);
}

/* ---- keys ---- */
static void wait_release(uint8_t key){
    long n = 0;
    while (get_key_state(key)) {
        keypad_read();
        if (++n > 3000000L) break;
    }
}

/* Interrupt handler table read. This is exactly the read
 * libsh4a get_interrupt performs (table base 0xFD800000,
 * byte offset (code - 0x40) / 8; verified by disassembly),
 * done locally so the table-writing and cli/sei routines
 * from the same library object are not linked into the elf. */
static unsigned long read_handler(int code){
    volatile unsigned long *table =
        (volatile unsigned long *)0xFD800000UL;
    return table[(code - 0x40) / 0x20];
}

/* ---- RTC seconds of day (same method as MemTest) ---- */
static int rtc_seconds(void){
    struct rtc_time tm;
    rtc_get_time(&tm);
    return bcd2bin(tm.hours) * 3600 + bcd2bin(tm.minutes) * 60 +
           bcd2bin(tm.seconds);
}

/* ---- screens ---- */
static void draw_info(void){
    char buf[48]; char *p;
    clear_screen();
    line(0, "BLProbe stage4 (lid diff test)", COL_AMBER);
    if (syscall_read) {
        p = cat_str(buf, "syscall entry: 0x");
        cat_hex(p, syscall_entry, 8);
    } else {
        cat_str(buf, "syscall entry: not read (F1)");
    }
    line(1, buf, COL_WHITE);
    p = cat_str(buf, "boot SR: 0x");
    p = cat_hex(p, boot_sr, 8);
    p = cat_str(p, " IMASK=");
    cat_num(p, (boot_sr >> 4) & 0xF);
    line(2, buf, COL_WHITE);
    if (handler_stage == 0) {
        line(3, "handlers: not read (F2)", COL_WHITE);
    } else if (handler_stage == 1) {
        p = cat_str(buf, "handler 0x400 -> 0x");
        cat_hex(p, handler_400, 8);
        line(3, buf, COL_WHITE);
        line(4, "  (F2 again: scan all codes)", COL_GRAY);
    } else {
        p = cat_str(buf, "handlers nonzero: ");
        p = cat_num(p, (unsigned long)h_count);
        p = cat_str(p, " / ");
        cat_num(p, CODE_COUNT);
        line(3, buf, COL_WHITE);
        line(4, "  (code 0x040..0xFE0 step 0x20)", COL_GRAY);
    }
    if (intc_stage == 0)
        line(5, "INTC: not read (F4)", COL_WHITE);
    else {
        p = cat_str(buf, "INTC prio8 sources: ");
        cat_num(p, (unsigned long)p8_count);
        line(5, buf, COL_WHITE);
    }
    p = cat_str(buf, "IMASK test level: < ");
    p = cat_num(p, (unsigned long)test_level);
    cat_str(p, " >  (L/R)");
    line(6, buf, COL_GREEN);
    line(7, "ENTER: start 40s test", COL_WHITE);
    line(8, "F1: read syscall entry", COL_WHITE);
    if (handler_stage == 0)
        line(9, "F2: read handler 0x400", COL_WHITE);
    else if (handler_stage == 1)
        line(9, "F2: scan all handlers", COL_WHITE);
    else
        line(9, "F2: rescan handlers", COL_WHITE);
    if (handler_stage == 2)
        line(10, "F3: handlers list", COL_WHITE);
    else
        line(10, "F3: handlers (scan first)", COL_GRAY);
    if (intc_stage == 0)
        line(11, "F4: read INTC priority regs", COL_WHITE);
    else if (intc_stage == 1)
        line(11, "F4: read INTC mask regs", COL_WHITE);
    else
        line(11, "F4: INTC dump screens", COL_WHITE);
    if (rtc_test_result == 1)
        line(12, "F5: RTC mask test (restored OK)", COL_GREEN);
    else if (rtc_test_result == 2)
        line(12, "F5: RTC mask test (restore NG!)", COL_AMBER);
    else if (rtc_test_result == 3)
        line(12, "F5: RTC mask test (was masked)", COL_AMBER);
    else
        line(12, "F5: RTC PRI mask test 40s", COL_WHITE);
    line(13, "F6: lid switch diff test", COL_WHITE);
    line(14, "BACK/POWER: exit", COL_WHITE);
    present();
}

/* Marker shown before a gated read, so a crash identifies
 * the read that caused it. The busy loop lets the DMA
 * copy finish and the marker actually appear. */
static void draw_marker(const char *s){
    long i;
    clear_screen();
    line(0, s, COL_AMBER);
    line(2, "If it stops on this screen,", COL_WHITE);
    line(3, "this read is the cause.", COL_WHITE);
    present();
    for (i = 0; i < 3000000L; i++) ;
}

static void draw_not_scanned(void){
    clear_screen();
    line(0, "HANDLERS not scanned yet.", COL_AMBER);
    line(2, "On INFO, press F2 twice:", COL_WHITE);
    line(3, " 1st: read code 0x400 only", COL_WHITE);
    line(4, " 2nd: scan all codes", COL_WHITE);
    line(6, "F3/ENTER: INFO  BACK: exit", COL_GRAY);
    present();
}

static void draw_handlers(int page, int pages){
    char buf[48]; char *p;
    int i, start = page * PAGE_SIZE;
    clear_screen();
    p = cat_str(buf, "HANDLERS page ");
    p = cat_num(p, (unsigned long)(page + 1));
    p = cat_str(p, "/");
    cat_num(p, (unsigned long)pages);
    line(0, buf, COL_AMBER);
    for (i = 0; i < PAGE_SIZE && start + i < h_count; i++) {
        p = cat_str(buf, "0x");
        p = cat_hex(p, h_code[start + i], 3);
        p = cat_str(p, " -> 0x");
        cat_hex(p, h_addr[start + i], 8);
        line(1 + i, buf, COL_WHITE);
    }
    line(14, "UP/DOWN: page  F3: INFO  BACK: exit", COL_GRAY);
    present();
}


/* ---- stage 2: INTC reads and screens ---- */
static void build_p8_list(void){
    int i, f;
    p8_count = 0;
    for (i = 0; i < 8; i++) {
        int prio = (int)((intpri00 >> (28 - i * 4)) & 0xF);
        if (prio == 8) {
            char *p = cat_str(p8_label[p8_count], "INTPRI IRQ");
            cat_num(p, (unsigned long)i);
            p8_count++;
        }
    }
    for (i = 0; i < 12; i++) {
        for (f = 0; f < 4; f++) {
            int prio = (ipr[i] >> (12 - f * 4)) & 0xF;
            if (prio == 8) {
                char *p = cat_str(p8_label[p8_count], "IPR");
                *p++ = (char)('A' + i); *p = 0;
                p = cat_str(p, " ");
                cat_str(p, ipr_names[i][f]);
                p8_count++;
            }
        }
    }
}
static void read_intc_prio(void){
    int i;
    intpri00 = *(volatile unsigned long *)0xA4140010UL;
    for (i = 0; i < 12; i++)
        ipr[i] = *(volatile uint16_t *)(0xA4080000UL + i * 4);
    build_p8_list();
}
static void read_intc_rest(void){
    int i;
    icr0 = *(volatile uint16_t *)0xA4140000UL;
    icr1 = *(volatile uint16_t *)0xA414001CUL;
    intreq00 = *(volatile uint8_t *)0xA4140024UL;
    intmsk00 = *(volatile uint8_t *)0xA4140044UL;
    nmifcr = *(volatile uint16_t *)0xA41400C0UL;
    userimsk = *(volatile unsigned long *)0xA4700000UL;
    for (i = 0; i < 13; i++)
        imr[i] = *(volatile uint8_t *)(0xA4080080UL + i * 4);
}
/* Page 0: raw priority registers + first prio8 sources.
 * Later pages: remaining prio8 sources, 12 per page. */
static int intc_prio_pages(void){
    int rest = p8_count - 5;
    if (rest <= 0) return 1;
    return 1 + (rest + PAGE_SIZE - 1) / PAGE_SIZE;
}
static void draw_intc_prio(int page){
    char buf[48]; char *p;
    int i, pages = intc_prio_pages();
    clear_screen();
    p = cat_str(buf, "INTC PRIO page ");
    p = cat_num(p, (unsigned long)(page + 1));
    p = cat_str(p, "/");
    cat_num(p, (unsigned long)pages);
    line(0, buf, COL_AMBER);
    if (page == 0) {
        p = cat_str(buf, "INTPRI00=");
        cat_hex(p, intpri00, 8);
        line(1, buf, COL_WHITE);
        for (i = 0; i < 6; i++) {
            p = cat_str(buf, "IPR");
            *p++ = (char)('A' + i * 2); *p++ = '='; *p = 0;
            p = cat_hex(p, ipr[i * 2], 4);
            p = cat_str(p, " IPR");
            *p++ = (char)('A' + i * 2 + 1); *p++ = '='; *p = 0;
            cat_hex(p, ipr[i * 2 + 1], 4);
            line(2 + i, buf, COL_WHITE);
        }
        p = cat_str(buf, "PRIO8 sources: ");
        cat_num(p, (unsigned long)p8_count);
        line(8, buf, COL_GREEN);
        for (i = 0; i < 5 && i < p8_count; i++)
            line(9 + i, p8_label[i], COL_GREEN);
    } else {
        int start = 5 + (page - 1) * PAGE_SIZE;
        line(1, "PRIO8 sources (cont.):", COL_GREEN);
        for (i = 0; i < PAGE_SIZE && start + i < p8_count; i++)
            line(2 + i, p8_label[start + i], COL_GREEN);
    }
    line(14, "UP/DN:page F4:mask F3:INFO", COL_GRAY);
    present();
}
static void draw_intc_raw(void){
    char buf[48]; char *p;
    int i;
    clear_screen();
    line(0, "INTC MASK/CTRL (raw)", COL_AMBER);
    p = cat_str(buf, "ICR0=");
    p = cat_hex(p, icr0, 4);
    p = cat_str(p, " ICR1=");
    cat_hex(p, icr1, 4);
    line(1, buf, COL_WHITE);
    p = cat_str(buf, "INTREQ00=");
    p = cat_hex(p, intreq00, 2);
    p = cat_str(p, " INTMSK00=");
    cat_hex(p, intmsk00, 2);
    line(2, buf, COL_WHITE);
    p = cat_str(buf, "NMIFCR=");
    p = cat_hex(p, nmifcr, 4);
    p = cat_str(p, " USERIMSK=");
    cat_hex(p, userimsk, 8);
    line(3, buf, COL_WHITE);
    for (i = 0; i < 13; i += 2) {
        p = cat_str(buf, "IMR");
        p = cat_num(p, (unsigned long)i);
        p = cat_str(p, "=");
        p = cat_hex(p, imr[i], 2);
        if (i + 1 < 13) {
            p = cat_str(p, " IMR");
            p = cat_num(p, (unsigned long)(i + 1));
            p = cat_str(p, "=");
            cat_hex(p, imr[i + 1], 2);
        }
        line(4 + i / 2, buf, COL_WHITE);
    }
    line(12, "IMR bit=1: masked (Table 13.5)", COL_GRAY);
    line(14, "F4:prio F3:INFO BACK:exit", COL_GRAY);
    present();
}

static void draw_test(int remaining){
    char buf[48]; char *p;
    clear_screen();
    p = cat_str(buf, "IMASK TEST level=");
    cat_num(p, (unsigned long)test_level);
    line(0, buf, COL_AMBER);
    p = cat_str(buf, "remaining: ");
    p = cat_num(p, (unsigned long)remaining);
    cat_str(p, " sec");
    line(2, buf, COL_GREEN);
    line(4, "Do not touch keys.", COL_WHITE);
    line(5, "BACK only: cancel", COL_WHITE);
    line(7, "Dim at ~30s if this level", COL_GRAY);
    line(8, "lets the dim interrupt through.", COL_GRAY);
    present();
}

static void draw_done(void){
    char buf[48]; char *p;
    clear_screen();
    p = cat_str(buf, "DONE level=");
    cat_num(p, (unsigned long)test_level);
    line(0, buf, COL_AMBER);
    line(2, "dim? report in chat", COL_GREEN);
    line(4, "If dimmed: exit and relaunch", COL_WHITE);
    line(5, "for next level.", COL_WHITE);
    line(7, "ENTER/F3: INFO (if not dimmed)", COL_GRAY);
    line(8, "BACK/POWER: exit", COL_GRAY);
    present();
}


/* ---- stage 3: RTC periodic interrupt (PRI) mask test ----
 * SH7724 manual Section 13.3.8/13.3.9, Table 13.5 (see
 * INTC_NOTES.md): RTC ATI/PRI/CUI are IMR10/IMCR10 bits
 * 2/1/0. On XD-A4800 IMR10=0x15, so ATI and CUI are
 * already masked and only PRI (bit1) is live; that is
 * the priority-8 dimming interrupt. Writing 1 to an IMR
 * bit masks it (0 bits are ignored); writing 1 to the
 * IMCR bit clears the mask. Reserved bits must be
 * written 0, so both writes are exactly 0x02.
 * rtc_get_time reads the RTC time registers directly
 * (libsh4a disassembly), so the countdown keeps working
 * while PRI is masked; the RTC counter itself also
 * keeps running. PEF may stay pending while masked, so
 * one periodic interrupt may fire right after restore. */
#define IMR10_ADDR  0xA40800A8UL
#define IMCR10_ADDR 0xA40800E8UL
#define RTC_PRI_BIT 0x02

static uint8_t read_imr10(void){
    return *(volatile uint8_t *)IMR10_ADDR;
}
/* Unmask PRI via IMCR10 and verify by reading IMR10.
 * Caller must already hold IMASK=0xF so the pending PRI
 * does not fire until SR is restored on exit.
 * Returns 1 if bit1 reads back 0. */
static int restore_rtc_pri(void){
    int tries;
    for (tries = 0; tries < 2; tries++) {
        *(volatile uint8_t *)IMCR10_ADDR = RTC_PRI_BIT;
        if (!(read_imr10() & RTC_PRI_BIT)) return 1;
    }
    return 0;
}
static void draw_rtc_marker(const char *s){
    long i;
    clear_screen();
    line(0, s, COL_AMBER);
    line(2, "RTC PRI mask test (F5).", COL_WHITE);
    line(3, "If it stops on this screen,", COL_WHITE);
    line(4, "this step is the cause.", COL_WHITE);
    present();
    for (i = 0; i < 3000000L; i++) ;
}
static void draw_rtc_test(int remaining, uint8_t before,
                          uint8_t masked){
    char buf[48]; char *p;
    clear_screen();
    line(0, "RTC MASK TEST (IMASK=0)", COL_AMBER);
    p = cat_str(buf, "IMR10 before=");
    p = cat_hex(p, before, 2);
    p = cat_str(p, " masked=");
    cat_hex(p, masked, 2);
    line(1, buf, COL_WHITE);
    p = cat_str(buf, "remaining: ");
    p = cat_num(p, (unsigned long)remaining);
    cat_str(p, " sec");
    line(3, buf, COL_GREEN);
    line(5, "Do not touch keys.", COL_WHITE);
    line(6, "Close lid to test: does the", COL_WHITE);
    line(7, "screen turn off? Then open", COL_WHITE);
    line(8, "the lid and wait for DONE.", COL_WHITE);
    line(10, "BACK only: cancel + restore", COL_GRAY);
    line(11, "Dim at ~30s means PRI mask", COL_GRAY);
    line(12, "did not stop the dimming.", COL_GRAY);
    present();
}
/* Result screen shared by finish/cancel/already-masked.
 * Returns 1 = back to INFO, -1 = exit requested. */
static int rtc_result_screen(const char *title, uint8_t before,
                             uint8_t masked, uint8_t after,
                             int restored){
    char buf[48]; char *p;
    clear_screen();
    line(0, title, COL_AMBER);
    p = cat_str(buf, "IMR10 before=");
    p = cat_hex(p, before, 2);
    p = cat_str(p, " masked=");
    p = cat_hex(p, masked, 2);
    p = cat_str(p, " after=");
    cat_hex(p, after, 2);
    line(2, buf, COL_WHITE);
    if (restored > 0)
        line(3, "restored OK (PRI unmasked)", COL_GREEN);
    else if (restored == 0)
        line(3, "restored NG! PRI still masked", COL_AMBER);
    else
        line(3, "PRI was already masked: no write", COL_AMBER);
    line(5, "dim? lid off? report in chat", COL_GREEN);
    line(7, "If dimmed: exit and relaunch.", COL_WHITE);
    line(9, "ENTER/F3: INFO", COL_GRAY);
    line(10, "BACK/POWER: exit", COL_GRAY);
    present();
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER) || get_key_state(KEY_BACK))
            return -1;
        if (get_key_state(KEY_ENTER) ||
            get_key_state(KEY_FUNC_3)) {
            wait_release(KEY_ENTER);
            wait_release(KEY_FUNC_3);
            return 1;
        }
    }
}
/* Returns 1 = back to INFO, -1 = exit requested.
 * IMASK is 0xF on entry (INFO state) and on return,
 * except when exiting, where main restores boot SR. */
static int run_rtc_mask_test(void){
    uint8_t before, masked, after;
    int start, last_remaining = -1, restored;
    long loops = 0;
    draw_rtc_marker("RTC TEST: READING IMR10...");
    before = read_imr10();
    if (before & RTC_PRI_BIT) {
        rtc_test_result = 3;
        return rtc_result_screen("RTC MASK TEST ABORTED",
                                 before, before, before, -1);
    }
    draw_rtc_marker("MASKING RTC PRI (IMR10 bit1)...");
    *(volatile uint8_t *)IMR10_ADDR = RTC_PRI_BIT;
    masked = read_imr10();
    if (!(masked & RTC_PRI_BIT)) {
        /* Write did not take: nothing to restore. */
        rtc_test_result = 2;
        return rtc_result_screen("RTC MASK WRITE NG",
                                 before, masked, masked, 0);
    }
    start = rtc_seconds();
    set_imask(0);   /* all interrupts allowed except PRI */
    while (1) {
        int elapsed, remaining;
        keypad_read();
        if (get_key_state(KEY_POWER)) {
            set_imask(0xF);
            restored = restore_rtc_pri();
            rtc_test_result = restored ? 1 : 2;
            return -1;
        }
        if (get_key_state(KEY_BACK)) {
            wait_release(KEY_BACK);
            set_imask(0xF);
            restored = restore_rtc_pri();
            after = read_imr10();
            rtc_test_result = restored ? 1 : 2;
            return rtc_result_screen("RTC MASK CANCELLED",
                                     before, masked, after,
                                     restored);
        }
        elapsed = rtc_seconds() - start;
        if (elapsed < 0) elapsed += 86400;   /* midnight wrap */
        remaining = TEST_SECONDS - elapsed;
        if (remaining <= 0) break;
        if (remaining != last_remaining) {
            last_remaining = remaining;
            draw_rtc_test(remaining, before, masked);
        }
        /* Failsafe if RTC never advances: do not hang
         * forever with PRI masked. */
        if (++loops > 200000000L) break;
    }
    set_imask(0xF);
    restored = restore_rtc_pri();
    after = read_imr10();
    rtc_test_result = restored ? 1 : 2;
    return rtc_result_screen("RTC MASK DONE",
                             before, masked, after, restored);
}


/* ---- stage 4: lid switch diff test (read-only, F6) ----
 * SH7724 manual Section 48 (PFC), Table 48.2: PxDR data
 * registers at 0xA4050120.. (8-bit), PxCR control
 * registers at 0xA4050100.. (16-bit). PxDR read returns
 * the pin level only for pins in general-port input
 * mode (PxCR mode 10/11); output pins and multiplexed
 * functions read back the register value (48.2.24).
 * PxCR mode per pin, 2 bits from bit1-0 for pin0:
 * 00 other function, 01 output, 10 input pull-up on,
 * 11 input pull-up off (48.2.1).
 * INTREQ00 (0xA4140024, 8-bit): IRQ0..IRQ7 request bits
 * 7..0, unaffected by INTPRI00/INTMSK00 masking; read
 * has no clear side effect (13.3.5). On XD-A4800
 * ICR1=AB00: IRQ0/1/2 low-level sense, IRQ3 high-level
 * (masked, INTMSK00=10), IRQ4-7 falling edge, priority
 * D/D/5/0 (INTPRI00=DD500000). ICR0 (0xA4140000) bit15
 * NMIL is the NMI pin level (13.3.1).
 * KEYSC registers are deliberately not watched: key
 * matrix scanning noise and unknown read effects.
 * Method: 3 s baseline with lid open (bits that flicker
 * are excluded), then up to 60 s of watching at
 * IMASK=0xF while the user closes the lid for a few
 * seconds and reopens it. Changed bits accumulate. */
#define LID_PORTS 23
#define LID_REGS 25   /* 23 PxDR + INTREQ00 + ICR0 */
static const char lid_letters[LID_PORTS + 1] =
    "ABCDEFGHJKLMNQRSTUVW" "XYZ";
static const unsigned long lid_dr_addr[LID_PORTS] = {
    0xA4050120UL, 0xA4050122UL, 0xA4050124UL, 0xA4050126UL,
    0xA4050128UL, 0xA405012AUL, 0xA405012CUL, 0xA405012EUL,
    0xA4050130UL, 0xA4050132UL, 0xA4050134UL, 0xA4050136UL,
    0xA4050138UL, 0xA405013AUL, 0xA405013CUL, 0xA405013EUL,
    0xA4050160UL, 0xA4050162UL, 0xA4050164UL, 0xA4050166UL,
    0xA4050168UL, 0xA405016AUL, 0xA405016CUL
};
static const unsigned long lid_cr_addr[LID_PORTS] = {
    0xA4050100UL, 0xA4050102UL, 0xA4050104UL, 0xA4050106UL,
    0xA4050108UL, 0xA405010AUL, 0xA405010CUL, 0xA405010EUL,
    0xA4050110UL, 0xA4050112UL, 0xA4050114UL, 0xA4050116UL,
    0xA4050118UL, 0xA405011AUL, 0xA405011CUL, 0xA405011EUL,
    0xA4050140UL, 0xA4050142UL, 0xA4050144UL, 0xA4050146UL,
    0xA4050148UL, 0xA405014AUL, 0xA405014CUL
};
static unsigned long lid_base[LID_REGS];
static unsigned long lid_diff[LID_REGS];
static unsigned long lid_now[LID_REGS];
static unsigned long lid_stable[LID_REGS];
static uint16_t lid_pxcr[LID_PORTS];
static char lid_lines[100][40];
static int lid_line_count;

static unsigned long read_lid_reg(int i){
    if (i < LID_PORTS)
        return *(volatile uint8_t *)lid_dr_addr[i];
    if (i == LID_PORTS)
        return *(volatile uint8_t *)0xA4140024UL; /* INTREQ00 */
    return *(volatile uint16_t *)0xA4140000UL;    /* ICR0 */
}
static char *cat_lid_name(char *dst, int i){
    if (i < LID_PORTS) {
        char *p = cat_str(dst, "P");
        *p++ = lid_letters[i]; *p = 0;
        return cat_str(p, "DR");
    }
    if (i == LID_PORTS) return cat_str(dst, "INTREQ");
    return cat_str(dst, "ICR0");
}
static int lid_changed_count(void){
    int i, n = 0;
    for (i = 0; i < LID_REGS; i++)
        if (lid_diff[i]) n++;
    return n;
}
static void draw_lid_intro(void){
    clear_screen();
    line(0, "LID DIFF TEST (read-only)", COL_AMBER);
    line(2, "Keep the lid OPEN.", COL_WHITE);
    line(3, "ENTER: 3s baseline, then", COL_WHITE);
    line(4, "watch up to 60s.", COL_WHITE);
    line(6, "During watching: close the", COL_WHITE);
    line(7, "lid for ~5 sec, then open", COL_WHITE);
    line(8, "it again and press ENTER.", COL_WHITE);
    line(10, "Changed bits are collected", COL_GRAY);
    line(11, "even while the lid is shut.", COL_GRAY);
    line(13, "ENTER: start  BACK: cancel", COL_WHITE);
    line(14, "POWER: exit", COL_WHITE);
    present();
}
static void draw_lid_phase(const char *title, int remaining){
    char buf[48]; char *p;
    clear_screen();
    line(0, title, COL_AMBER);
    p = cat_str(buf, "remaining: ");
    p = cat_num(p, (unsigned long)remaining);
    cat_str(p, " sec");
    line(2, buf, COL_GREEN);
    if (title[0] == 'B') {
        line(4, "Keep the lid OPEN.", COL_WHITE);
        line(5, "Recording stable bits...", COL_WHITE);
    } else {
        line(4, "Close lid ~5s, then open.", COL_WHITE);
        line(5, "ENTER: finish  BACK: cancel", COL_WHITE);
        p = cat_str(buf, "changed regs so far: ");
        cat_num(p, (unsigned long)lid_changed_count());
        line(7, buf, COL_WHITE);
    }
    present();
}
static void build_lid_result(void){
    int i, b;
    lid_line_count = 0;
    for (i = 0; i < LID_REGS; i++) {
        char *p;
        int digits = (i == LID_REGS - 1) ? 4 : 2;
        if (!lid_diff[i]) continue;
        if (lid_line_count >= 98) break;
        p = cat_lid_name(lid_lines[lid_line_count], i);
        p = cat_str(p, " base=");
        p = cat_hex(p, lid_base[i], digits);
        p = cat_str(p, " diff=");
        p = cat_hex(p, lid_diff[i], digits);
        p = cat_str(p, " now=");
        cat_hex(p, lid_now[i], digits);
        lid_line_count++;
        for (b = 0; b < 16 && lid_line_count < 100; b++) {
            int mode;
            if (!(lid_diff[i] & (1UL << b))) continue;
            p = cat_str(lid_lines[lid_line_count], "  ");
            if (i < LID_PORTS) {
                p = cat_str(p, "PT");
                *p++ = lid_letters[i];
                *p++ = (char)('0' + b); *p = 0;
                mode = (lid_pxcr[i] >> (b * 2)) & 3;
                cat_str(p, mode == 0 ? " func" :
                        mode == 1 ? " out" :
                        mode == 2 ? " inPU" : " in");
            } else if (i == LID_PORTS) {
                p = cat_str(p, "IRQ");
                p = cat_num(p, (unsigned long)(7 - b));
                cat_str(p, " req");
            } else if (b == 15) {
                cat_str(p, "NMIL (NMI pin)");
            } else {
                p = cat_str(p, "bit");
                cat_num(p, (unsigned long)b);
            }
            lid_line_count++;
        }
    }
    if (lid_line_count == 0) {
        cat_str(lid_lines[0], "No changed bits.");
        cat_str(lid_lines[1], "Lid switch is not visible");
        cat_str(lid_lines[2], "in PxDR / INTREQ / ICR0,");
        cat_str(lid_lines[3], "or it needs OS processing.");
        lid_line_count = 4;
    }
}
static int lid_result_screen(void){
    int page = 0;
    int pages = (lid_line_count + PAGE_SIZE - 1) / PAGE_SIZE;
    if (pages < 1) pages = 1;
    build_lid_result();
    pages = (lid_line_count + PAGE_SIZE - 1) / PAGE_SIZE;
    if (pages < 1) pages = 1;
    while (1) {
        char buf[48]; char *p;
        int i, start = page * PAGE_SIZE;
        clear_screen();
        p = cat_str(buf, "LID DIFF RESULT page ");
        p = cat_num(p, (unsigned long)(page + 1));
        p = cat_str(p, "/");
        cat_num(p, (unsigned long)pages);
        line(0, buf, COL_AMBER);
        for (i = 0; i < PAGE_SIZE && start + i < lid_line_count;
             i++)
            line(1 + i, lid_lines[start + i],
                 lid_lines[start + i][0] == ' ' ?
                 COL_GREEN : COL_WHITE);
        line(14, "UP/DN:page ENTER:INFO BACK:exit",
             COL_GRAY);
        present();
        while (1) {
            keypad_read();
            if (get_key_state(KEY_POWER) ||
                get_key_state(KEY_BACK))
                return -1;
            if (get_key_state(KEY_ENTER) ||
                get_key_state(KEY_FUNC_3)) {
                wait_release(KEY_ENTER);
                wait_release(KEY_FUNC_3);
                return 1;
            }
            if (get_key_state(KEY_DOWN) ||
                get_key_state(KEY_PAGE_DOWN)) {
                wait_release(KEY_DOWN);
                wait_release(KEY_PAGE_DOWN);
                if (page < pages - 1) page++;
                break;
            }
            if (get_key_state(KEY_UP) ||
                get_key_state(KEY_PAGE_UP)) {
                wait_release(KEY_UP);
                wait_release(KEY_PAGE_UP);
                if (page > 0) page--;
                break;
            }
        }
    }
}
/* Returns 1 = back to INFO, -1 = exit requested.
 * IMASK stays 0xF the whole time (INFO state), so the
 * screen does not dim and the OS does not react to the
 * lid; only raw input bits are watched. */
static int run_lid_diff_test(void){
    int i, start, last_remaining, elapsed, remaining;
    long loops;
    draw_marker("READING GPIO/IRQ REGS...");
    for (i = 0; i < LID_PORTS; i++)
        lid_pxcr[i] = *(volatile uint16_t *)lid_cr_addr[i];
    for (i = 0; i < LID_REGS; i++) {
        lid_base[i] = read_lid_reg(i);
        lid_diff[i] = 0;
        lid_now[i] = lid_base[i];
        lid_stable[i] = (i == LID_REGS - 1) ? 0xFFFFUL : 0xFFUL;
    }
    draw_lid_intro();
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER)) return -1;
        if (get_key_state(KEY_BACK)) {
            wait_release(KEY_BACK);
            return 1;
        }
        if (get_key_state(KEY_ENTER)) {
            wait_release(KEY_ENTER);
            break;
        }
    }
    /* Baseline: 3 s with lid open; flickering bits are
     * removed from the stable mask. Re-capture the base
     * values now, in case they moved while the intro
     * screen was up. */
    for (i = 0; i < LID_PORTS; i++)
        lid_pxcr[i] = *(volatile uint16_t *)lid_cr_addr[i];
    for (i = 0; i < LID_REGS; i++) {
        lid_base[i] = read_lid_reg(i);
        lid_now[i] = lid_base[i];
        lid_stable[i] = (i == LID_REGS - 1) ? 0xFFFFUL : 0xFFUL;
    }
    start = rtc_seconds();
    last_remaining = -1;
    loops = 0;
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER)) return -1;
        if (get_key_state(KEY_BACK)) {
            wait_release(KEY_BACK);
            return 1;
        }
        for (i = 0; i < LID_REGS; i++) {
            unsigned long v = read_lid_reg(i);
            lid_stable[i] &= ~(v ^ lid_base[i]);
            lid_now[i] = v;
        }
        elapsed = rtc_seconds() - start;
        if (elapsed < 0) elapsed += 86400;
        remaining = 3 - elapsed;
        if (remaining <= 0) break;
        if (remaining != last_remaining) {
            last_remaining = remaining;
            draw_lid_phase("BASELINE (lid open)", remaining);
        }
        if (++loops > 200000000L) break;
    }
    /* Watching: up to 60 s; user closes lid ~5 s and
     * reopens it, then presses ENTER to finish. */
    for (i = 0; i < LID_REGS; i++) lid_diff[i] = 0;
    start = rtc_seconds();
    last_remaining = -1;
    loops = 0;
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER)) return -1;
        if (get_key_state(KEY_BACK)) {
            wait_release(KEY_BACK);
            return 1;
        }
        if (get_key_state(KEY_ENTER)) {
            wait_release(KEY_ENTER);
            break;
        }
        for (i = 0; i < LID_REGS; i++) {
            unsigned long v = read_lid_reg(i);
            lid_diff[i] |= (v ^ lid_base[i]) & lid_stable[i];
            lid_now[i] = v;
        }
        elapsed = rtc_seconds() - start;
        if (elapsed < 0) elapsed += 86400;
        remaining = 60 - elapsed;
        if (remaining <= 0) break;
        if (remaining != last_remaining) {
            last_remaining = remaining;
            draw_lid_phase("WATCHING (close/open lid)",
                           remaining);
        }
        if (++loops > 400000000L) break;
    }
    return lid_result_screen();
}

/* Run the 40 s test at test_level. Returns 0 = finished or
 * cancelled (back to INFO/DONE), -1 = exit requested. */
static int run_test(void){
    int start, last_remaining = -1;
    long loops = 0;
    set_imask(test_level);
    start = rtc_seconds();
    while (1) {
        int elapsed, remaining;
        keypad_read();
        if (get_key_state(KEY_POWER)) return -1;
        if (get_key_state(KEY_BACK)) {
            wait_release(KEY_BACK);
            set_imask(0xF);
            return 0;   /* cancelled: caller redraws INFO */
        }
        elapsed = rtc_seconds() - start;
        if (elapsed < 0) elapsed += 86400;   /* midnight wrap */
        remaining = TEST_SECONDS - elapsed;
        if (remaining <= 0) break;
        if (remaining != last_remaining) {
            last_remaining = remaining;
            draw_test(remaining);
        }
        /* Failsafe if RTC never advances: do not hang forever
         * with interrupts partly unmasked. */
        if (++loops > 200000000L) break;
    }
    set_imask(0xF);
    draw_done();
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER) || get_key_state(KEY_BACK))
            return -1;
        if (get_key_state(KEY_ENTER)) {
            wait_release(KEY_ENTER);
            return 1;   /* back to INFO */
        }
        if (get_key_state(KEY_FUNC_3)) {
            wait_release(KEY_FUNC_3);
            return 1;
        }
    }
}

int main(void *ptr){
    int screen = 0;   /* 0=INFO 1=HANDLERS 2=not scanned
                       * 3=INTC prio 4=INTC raw */
    int page = 0, pages = 1, code;
    if (*(long *)ptr == 1) return -1;

    boot_sr = read_sr();
    set_imask(0xF);   /* do not dim while reading */
    test_level = 7;
    /* No risky reads at startup (see header comment):
     * syscall entry and handler table are read only on
     * F1 / F2, after a marker screen. */

    draw_info();
    while (1) {
        keypad_read();
        if (get_key_state(KEY_POWER) || get_key_state(KEY_BACK))
            break;
        if (screen == 0) {
            if (get_key_state(KEY_LEFT)) {
                wait_release(KEY_LEFT);
                if (test_level > 0) test_level--;
                draw_info();
            } else if (get_key_state(KEY_RIGHT)) {
                wait_release(KEY_RIGHT);
                if (test_level < 15) test_level++;
                draw_info();
            } else if (get_key_state(KEY_FUNC_1)) {
                wait_release(KEY_FUNC_1);
                draw_marker("READING SYSCALL ENTRY...");
                syscall_entry =
                    *(volatile unsigned long *)0x74000000UL;
                syscall_read = 1;
                draw_info();
            } else if (get_key_state(KEY_FUNC_2)) {
                wait_release(KEY_FUNC_2);
                if (handler_stage == 0) {
                    draw_marker("READING HANDLER 0x400...");
                    handler_400 = read_handler(0x400);
                    handler_stage = 1;
                } else {
                    draw_marker("SCANNING HANDLERS...");
                    h_count = 0;
                    for (code = CODE_FIRST; code <= CODE_LAST;
                         code += CODE_STEP) {
                        unsigned long addr =
                            read_handler(code);
                        if (addr != 0) {
                            h_code[h_count] = (uint16_t)code;
                            h_addr[h_count] = addr;
                            h_count++;
                        }
                    }
                    handler_stage = 2;
                    pages = (h_count + PAGE_SIZE - 1) / PAGE_SIZE;
                    if (pages < 1) pages = 1;
                }
                draw_info();
            } else if (get_key_state(KEY_FUNC_3)) {
                wait_release(KEY_FUNC_3);
                page = 0;
                if (handler_stage == 2) {
                    screen = 1;
                    draw_handlers(page, pages);
                } else {
                    screen = 2;
                    draw_not_scanned();
                }
            } else if (get_key_state(KEY_FUNC_4)) {
                wait_release(KEY_FUNC_4);
                if (intc_stage == 0) {
                    draw_marker("READING INTC PRIO...");
                    read_intc_prio();
                    intc_stage = 1;
                    screen = 3; page = 0;
                    draw_intc_prio(page);
                } else if (intc_stage == 1) {
                    draw_marker("READING INTC MASKS...");
                    read_intc_rest();
                    intc_stage = 2;
                    screen = 4;
                    draw_intc_raw();
                } else {
                    draw_marker("READING INTC PRIO...");
                    read_intc_prio();
                    screen = 3; page = 0;
                    draw_intc_prio(page);
                }
            } else if (get_key_state(KEY_FUNC_5)) {
                int r;
                wait_release(KEY_FUNC_5);
                r = run_rtc_mask_test();
                if (r < 0) break;
                screen = 0;
                draw_info();
            } else if (get_key_state(KEY_FUNC_6)) {
                int r;
                wait_release(KEY_FUNC_6);
                r = run_lid_diff_test();
                if (r < 0) break;
                screen = 0;
                draw_info();
            } else if (get_key_state(KEY_ENTER)) {
                int r;
                wait_release(KEY_ENTER);
                r = run_test();
                if (r < 0) break;
                screen = 0;
                draw_info();
            }
        } else if (screen == 2) {
            if (get_key_state(KEY_FUNC_3) ||
                get_key_state(KEY_ENTER)) {
                wait_release(KEY_FUNC_3);
                wait_release(KEY_ENTER);
                screen = 0;
                draw_info();
            }
        } else if (screen == 3 || screen == 4) {
            if (get_key_state(KEY_FUNC_3) ||
                get_key_state(KEY_ENTER)) {
                wait_release(KEY_FUNC_3);
                wait_release(KEY_ENTER);
                screen = 0;
                draw_info();
            } else if (get_key_state(KEY_FUNC_4)) {
                wait_release(KEY_FUNC_4);
                if (screen == 3) {
                    draw_marker("READING INTC MASKS...");
                    read_intc_rest();
                    intc_stage = 2;
                    screen = 4;
                    draw_intc_raw();
                } else {
                    draw_marker("READING INTC PRIO...");
                    read_intc_prio();
                    screen = 3; page = 0;
                    draw_intc_prio(page);
                }
            } else if (screen == 3 &&
                       (get_key_state(KEY_DOWN) ||
                        get_key_state(KEY_PAGE_DOWN))) {
                wait_release(KEY_DOWN);
                wait_release(KEY_PAGE_DOWN);
                if (page < intc_prio_pages() - 1) page++;
                draw_intc_prio(page);
            } else if (screen == 3 &&
                       (get_key_state(KEY_UP) ||
                        get_key_state(KEY_PAGE_UP))) {
                wait_release(KEY_UP);
                wait_release(KEY_PAGE_UP);
                if (page > 0) page--;
                draw_intc_prio(page);
            }
        } else {
            if (get_key_state(KEY_FUNC_3)) {
                wait_release(KEY_FUNC_3);
                screen = 0;
                draw_info();
            } else if (get_key_state(KEY_DOWN) ||
                       get_key_state(KEY_PAGE_DOWN)) {
                wait_release(KEY_DOWN);
                wait_release(KEY_PAGE_DOWN);
                if (page < pages - 1) page++;
                draw_handlers(page, pages);
            } else if (get_key_state(KEY_UP) ||
                       get_key_state(KEY_PAGE_UP)) {
                wait_release(KEY_UP);
                wait_release(KEY_PAGE_UP);
                if (page > 0) page--;
                draw_handlers(page, pages);
            }
        }
    }
    restore_sr();
    return -2;
}
