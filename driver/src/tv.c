/* tv.c - the two packets that tell a TV what a game's frames are (tv.h).
 *
 * The DE10-Nano's HDMI transmitter (ADV7513) is on the HPS's I2C bus 1: its main map at 0x39,
 * its packet memory where register 0x45 says (0x38), the TV's EDID as it read it at 0x3F.
 * MiSTer's main program sets it up at every core load and video mode and leaves these packets
 * alone afterwards (with vrr_mode=0, its default), so a program writes them after its start;
 * the next core load puts everything back. Every transfer is one SMBus transaction, so main's
 * own traffic cannot come between a register's address and its value.
 *
 * What an LG C1 showed (2026-11-14, driver 0.5.12):
 *   - with the FreeSync packet (AMD's) it takes fixed modes of any rate from 45 to 100 a second
 *     (1080p, glue.c's PND_HZ) and holds them steady; without it only the standard rates;
 *   - on the standard 1080p50 mode with both packets it went black for a moment now and then,
 *     and not once the two were switched off: the standard modes get no FreeSync packet;
 *   - it switches to its game mode for the HDMI Forum's vendor packet with the "auto low
 *     latency" bit (main's hdmi_game_mode did not do it);
 *   - frames of varying length (PND_VRR) it shows only after the mode's plain frames, in its
 *     game mode, and not well: with FreeSync the picture moves sideways with the frame's length
 *     and drops out when it changes much from one frame to the next. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include "tv.h"

/* On the MiSTer only (a Linux on ARM): a PC's /dev/i2c-1 is some other bus, and a build of the
 * driver for the host's checks leaves it alone */
/* the TV's game mode wanted (0.5.72): PND_TV_GAME's word, else Pinedra Collection's Settings, Display, TV
 * game mode (settings/all.cfg's tv_game=, 0 off), read once, for every program that draws with the driver:
 * Collection, its games and others' (the overlay's switch is for Collection's games alone; the TV is the
 * player's whatever runs). Asked for without either */
int tv_game_wanted(void)
{
    static int want = -1;
    if (want < 0) {
        const char *e = getenv("PND_TV_GAME");
        want = 1;
        if (e)
            want = atoi(e) != 0;
        else {
            FILE *f = fopen("/media/fat/pinedra/settings/all.cfg", "r");
            char line[96];
            while (f && fgets(line, sizeof line, f))
                if (!strncmp(line, "tv_game=", 8))
                    want = atoi(line + 8) != 0;
            if (f)
                fclose(f);
        }
    }
    return want;
}

#if defined(__linux__) && defined(__arm__)
/* linux/i2c-dev.h and linux/i2c.h, the things used of them */
#define TV_I2C_SLAVE_FORCE 0x0706
#define TV_I2C_SMBUS       0x0720
#define TV_I2C_BLOCK       8            /* I2C_SMBUS_I2C_BLOCK_DATA */
union tv_smbus_data { uint8_t byte; uint16_t word; uint8_t block[34]; };
struct tv_smbus_ioctl { uint8_t read_write; uint8_t command; uint32_t size; union tv_smbus_data *data; };

static int bus_open(int addr)
{
    int fd = open("/dev/i2c-1", O_RDWR);
    if (fd < 0)
        return -1;
    /* the kernel has no driver on these addresses; main talks to them from user space as well */
    if (ioctl(fd, TV_I2C_SLAVE_FORCE, addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int rd(int fd, int reg)
{
    union tv_smbus_data d = { 0 };
    struct tv_smbus_ioctl a = { 1, (uint8_t)reg, 2, &d };
    return ioctl(fd, TV_I2C_SMBUS, &a) < 0 ? -1 : d.byte;
}

/* n registers from reg on (32 at most) in one transfer (the chip counts on by itself); 0 if the
 * bus or the chip gave fewer */
static int rd_block(int fd, int reg, uint8_t *out, int n)
{
    union tv_smbus_data d = { 0 };
    struct tv_smbus_ioctl a = { 1, (uint8_t)reg, TV_I2C_BLOCK, &d };
    d.block[0] = (uint8_t)n;
    if (ioctl(fd, TV_I2C_SMBUS, &a) < 0 || d.block[0] != n)
        return 0;
    memcpy(out, d.block + 1, (size_t)n);
    return 1;
}

static int wr(int fd, int reg, int value)
{
    union tv_smbus_data d = { .byte = (uint8_t)value };
    struct tv_smbus_ioctl a = { 0, (uint8_t)reg, 2, &d };
    return ioctl(fd, TV_I2C_SMBUS, &a) < 0 ? -1 : 0;
}

/* the transmitter is there: its chip identification (0xF5, 0xF6 of the main map: 0x75, 0x11) */
static int main_open(void)
{
    int m = bus_open(0x39);
    if (m >= 0 && (rd(m, 0xF5) != 0x75 || rd(m, 0xF6) != 0x11)) {
        close(m);
        m = -1;
    }
    return m;
}

/* the screen's EDID as the transmitter read it (two blocks) into b: 0 with no screen, or one whose
 * first block is no EDID (a monitor without an extension block counts: tv_1080p) */
static int edid_read_any(uint8_t *b)
{
    int m = main_open();
    if (m < 0)
        return 0;
    /* a TV is there and its EDID was read (0x42: hot plug and receiver sense) */
    int state = rd(m, 0x42);
    close(m);
    if (state < 0 || (state & 0x60) != 0x60)
        return 0;
    int e = bus_open(0x3F);
    if (e < 0)
        return 0;
    /* 32 bytes a transfer (30 ms for all of it on the device, 190 ms byte by byte, which is how
     * main reads it and what is done for a part a block read does not give) */
    int ok = 1;
    for (int at = 0; at < 256 && ok; at += 32) {
        if (rd_block(e, at, b + at, 32))
            continue;
        for (int i = at; i < at + 32 && ok; i++) {
            int v = rd(e, i);
            if (v < 0)
                ok = 0;
            b[i] = (uint8_t)v;
        }
    }
    close(e);
    static const uint8_t head[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    return ok && !memcmp(b, head, 8);
}

/* ... a TV's: 0 with no TV, or one without data blocks in a first extension */
static int edid_read(uint8_t *b)
{
    return edid_read_any(b) && b[126] != 0 && b[128] == 2;
}

/* ... read once for a program's own questions at its start: NULL without one */
static const uint8_t *edid(void)
{
    static uint8_t b[256];
    static int got;
    if (!got && edid_read(b))
        got = 1;
    return got ? b : NULL;
}

/* a vendor block (tag 3) of the first extension's data blocks with the number n0-n1-n2 as the
 * block has it (lowest byte first) and at least 'least' bytes: where its length byte is, 0 without */
static int vendor(const uint8_t *b, int n0, int n1, int n2, int least)
{
    for (int i = 132, end = 128 + b[130]; i < end && i < 255;) {
        int tag = b[i] >> 5, n = b[i] & 31;
        if (i + n >= 256)
            break;
        if (tag == 3 && n >= least && b[i + 1] == n0 && b[i + 2] == n1 && b[i + 3] == n2)
            return i;
        i += n + 1;
    }
    return 0;
}

/* AMD's block (00-00-1A): a version, a byte of flags, the lowest and the highest rate */
static int range_of(const uint8_t *b, int *min_hz, int *max_hz)
{
    int i = vendor(b, 0x1A, 0, 0, 7);
    if (!i || !b[i + 6] || b[i + 7] <= b[i + 6])
        return 0;
    *min_hz = b[i + 6], *max_hz = b[i + 7];
    return 1;
}

int tv_range(int *min_hz, int *max_hz)
{
    const uint8_t *b = edid();
    return b && range_of(b, min_hz, max_hz);
}

/* a detailed timing (18 bytes) of 1920 x 1080, not interlaced */
static int dtd_1080p(const uint8_t *d)
{
    if (!d[0] && !d[1])                 /* a display descriptor, no timing */
        return 0;
    int w = d[2] | (d[4] & 0xF0) << 4, h = d[5] | (d[7] & 0xF0) << 4;
    return w == 1920 && h == 1080 && !(d[17] & 0x80);
}

/* 1920 x 1080 among the screen's modes: the first block's detailed timings or its standard ones (1920
 * wide at 16:9), or a CTA extension's video codes (1080p at 24 to 120) or detailed timings */
static int lists_1080p(const uint8_t *b)
{
    for (int i = 54; i <= 108; i += 18)
        if (dtd_1080p(b + i))
            return 1;
    for (int i = 38; i < 54; i += 2)
        if (b[i] == 1920 / 8 - 31 && b[i + 1] >> 6 == 3)
            return 1;
    if (!b[126] || b[128] != 2)
        return 0;
    int d = b[130];
    for (int i = 132, end = 128 + d; i < end && i < 255;) {
        int tag = b[i] >> 5, n = b[i] & 31;
        if (i + n >= 256)
            break;
        for (int k = i + 1; tag == 2 && k <= i + n; k++) {
            int vic = b[k] >= 129 && b[k] <= 192 ? b[k] & 0x7F : b[k];   /* (bit 7: native, codes 1 to 64) */
            if (vic == 16 || vic == 31 || (vic >= 32 && vic <= 34) || vic == 63 || vic == 64)
                return 1;
        }
        i += n + 1;
    }
    for (int i = 128 + d; d >= 4 && i + 18 <= 255 && (b[i] || b[i + 1]); i += 18)
        if (dtd_1080p(b + i))
            return 1;
    return 0;
}

int tv_1080p(void)
{
    static int known = -1;
    if (known < 0) {
        uint8_t b[256];
        known = edid_read_any(b) && lists_1080p(b);
    }
    return known;
}

int tv_range_now(int *min_hz, int *max_hz)
{
    /* its own copy, so that any thread may ask beside the program's own questions */
    uint8_t b[256];
    return !edid_read(b) ? -1 : range_of(b, min_hz, max_hz);
}

int tv_game_ok(void)
{
    /* the HDMI Forum's block (C4-5D-D8): its eighth byte's bit 1 is "auto low latency mode". A
     * source sends that block's packets to no TV without it */
    const uint8_t *b = edid();
    int i = b ? vendor(b, 0xD8, 0x5D, 0xC4, 8) : 0;
    return i && (b[i + 8] & 0x02);
}

static int saved;                   /* tv_follow changed the packets */
static uint8_t enables0;            /* the packets the transmitter sent before */

/* a packet of the transmitter's packet memory at 'at' (31 bytes: three of the header, the
 * packet's own): written while its "update" bit holds the old one on the wire. Sent as written:
 * an InfoFrame's checksum (the packet's first byte) is the caller's */
static int packet(int p, int at, const uint8_t *data, int n)
{
    int bad = wr(p, at + 0x1F, 0x80);
    for (int i = 0; i < 31; i++)
        bad |= wr(p, at + i, i < n ? data[i] : 0);
    return bad | wr(p, at + 0x1F, 0x00);
}

/* an InfoFrame's checksum: with it the header's three bytes and the packet's n make 0 */
static void checksum(uint8_t *d, int n)
{
    unsigned sum = 0;
    d[3] = 0;
    for (int i = 0; i < 3 + n; i++)
        sum += d[i];
    d[3] = (uint8_t)(0x100 - (sum & 0xFF));
}

/* writes the FreeSync packet (fs) and the game-mode packet (ll) and has both sent; 0 if the
 * transmitter could not be written */
static int tell(int fs, int min_hz, int max_hz, int ll)
{
    int m = main_open();
    if (m < 0)
        return 0;
    int at = rd(m, 0x45), p = at < 0 ? -1 : bus_open(at >> 1);
    if (p < 0) {
        close(m);
        return 0;
    }
    int en = rd(m, 0x40), bad = en < 0;
    if (!bad) {
        if (!saved)
            enables0 = (uint8_t)en;
        saved = 1;
        if (fs) {
            /* FreeSync, version 2 (the version the C1's EDID names; with main's version 1 it doubled
             * or dropped the picture sooner): the product-description packet's type, nine bytes,
             * AMD's number, "supported, enabled, active", the lowest and highest rate, a byte of
             * colour flags (none). In the slot of the gamut-metadata packet (0xA0): the transmitter
             * sends that one with every frame, and main, which writes its own product description
             * into that packet's own slot whenever the core's video changes or the OSD opens, leaves
             * this one alone */
            uint8_t d[13] = { 0x83, 0x02, 0x09, 0x00, 0x1A, 0x00, 0x00, 0x00, 0x00, 0x07, (uint8_t)min_hz, (uint8_t)max_hz, 0x00 };
            checksum(d, 10);
            bad |= packet(p, 0xA0, d, 13);
        }
        if (ll) {
            /* the HDMI Forum's vendor packet (its number C4-5D-D8, version 1) with the bit "auto low
             * latency mode", in spare packet 2 (0xE0; main switches spare packet 1 off whenever its
             * own VRR code runs) */
            uint8_t d[9] = { 0x81, 0x01, 0x05, 0x00, 0xD8, 0x5D, 0xC4, 0x01, 0x02 };
            checksum(d, 6);
            bad |= packet(p, 0xE0, d, 9);
        }
        /* sent: the gamut-metadata slot (bit 2), spare packet 2 (bit 1) */
        bad |= wr(m, 0x40, en | (fs ? 0x04 : 0) | (ll ? 0x02 : 0));
    }
    close(p);
    close(m);
    return !bad;
}

int tv_follow(int min_hz, int max_hz, int game)
{
    /* the game mode's packet beside it when asked and wanted (tv_game_wanted: PND_TV_GAME, Collection's
     * TV game mode), as game_mode() asks: until 0.5.65 it went along whatever that said */
    return tell(1, min_hz, max_hz, game && tv_game_ok() && tv_game_wanted());
}

int tv_game(void)
{
    return tv_game_ok() && tell(0, 0, 0, 1);
}

/* ---- HDR (0.5.52) ---------------------------------------------------------------------------
 * The HDR packet (CTA-861's "Dynamic Range and Mastering" InfoFrame, type 0x87, version 1, 26
 * bytes) with the HLG transfer (EOTF 3) and no mastering data, in spare packet 1 (0xC0; main's own
 * code uses that slot only for its VRR, off by default), and the colorimetry the AVI InfoFrame says
 * (main map 0x56, 0x57, written while 0x4A bit 6 holds the packet). HLG keeps a picture made for
 * SDR close to how it was, the TV's HDR brightness above it. Tried on an LG C1 with
 * tools/hdr/hdrtest (2026-11-25/26), three ways:
 *   TV_HDR_HLG    BT.2020 said, the picture turned into BT.2020's by the transmitter's colour matrix
 *                 (BT.709's primaries on the gamma-coded values: an approximation; no difference
 *                 from TV_HDR_709 could be seen, switching every 5 s for two minutes)
 *   TV_HDR_VIVID  BT.2020 said, the picture as it is: its colours stretched into the wider space
 *                 (oversaturated, as wanted for Pinedra Collection's visualizer)
 *   TV_HDR_709    BT.709 as main said it, the picture as it is: for a TV that takes HLG so and shows
 *                 TV_HDR_HLG's colours wrong
 * The matrix is composed with main's (a limited range over HDMI is a matrix of main's too). */
static int hdr_saved, hdr_now;
static uint8_t hdr_en0, hdr_avi[2], hdr_csc[24], hdr_slot[31];

int tv_hdr_ok(void)
{
    /* the CTA extension's HDR static metadata block (tag 7, extended tag 6): its transfers, bit 3 HLG */
    const uint8_t *b = edid();
    for (int i = b ? 132 : 256, end = b ? 128 + b[130] : 0; i < end && i < 254;) {
        int tag = b[i] >> 5, n = b[i] & 31;
        if (i + n >= 256)
            break;
        if (tag == 7 && n >= 2 && b[i + 1] == 0x06)
            return (b[i + 2] & 0x08) != 0;
        i += n + 1;
    }
    return 0;
}

/* the colour matrix's 12 values (13 bits each) and its range (0x18 bits 6:5: 4096, 2048 or 1024 make
 * 1.0) */
static void csc_values(const uint8_t *r, int *v)
{
    for (int i = 0; i < 12; i++) {
        int x = ((r[2 * i] & 0x1F) << 8) | r[2 * i + 1];
        v[i] = x & 0x1000 ? x - 0x2000 : x;
    }
}

static void csc_write(int m, const uint8_t *r)
{
    /* the coefficients held (0x1A bit 5) while they change */
    wr(m, 0x1A, r[2] | 0x20);
    for (int i = 0; i < 24; i++)
        if (i != 2)
            wr(m, 0x18 + i, r[i]);
    wr(m, 0x1A, r[2] & ~0x20);
}

int tv_hdr(int mode)
{
    if (mode && !tv_hdr_ok())
        return 0;
    if (!mode && !hdr_saved)
        return 1;
    int m = main_open();
    if (m < 0)
        return 0;
    int at = rd(m, 0x45), p = at < 0 ? -1 : bus_open(at >> 1);
    if (p < 0) {
        close(m);
        return 0;
    }
    int en = rd(m, 0x40), bad = en < 0;
    if (!bad && !hdr_saved) {
        hdr_en0 = (uint8_t)en;
        hdr_avi[0] = (uint8_t)rd(m, 0x56), hdr_avi[1] = (uint8_t)rd(m, 0x57);
        for (int i = 0; i < 24; i++)
            hdr_csc[i] = (uint8_t)rd(m, 0x18 + i);
        for (int i = 0; i < 31; i++)
            hdr_slot[i] = (uint8_t)rd(p, 0xC0 + i);
        hdr_saved = 1;
    }
    int r4a = rd(m, 0x4A);
    if (!bad && mode) {
        uint8_t d[30] = { 0x87, 0x01, 0x1A, 0x00, 0x03, 0x00 };
        checksum(d, 26);
        bad |= packet(p, 0xC0, d, 30);
        /* the colorimetry: BT.2020 RGB (C 11, extended EC 110), or main's */
        int b2 = mode == TV_HDR_709 ? hdr_avi[0] : (hdr_avi[0] & 0x3F) | 0xC0;
        int b3 = mode == TV_HDR_709 ? hdr_avi[1] : (hdr_avi[1] & 0x8F) | 0x60;
        bad |= wr(m, 0x4A, r4a | 0x40) | wr(m, 0x56, b2) | wr(m, 0x57, b3) | wr(m, 0x4A, r4a & ~0x40);
        uint8_t c[24];
        memcpy(c, hdr_csc, 24);
        if (mode == TV_HDR_HLG) {
            /* BT.709's primaries in BT.2020's (1.0 = 2048), then main's matrix */
            static const int k[3][3] = { { 1285, 674, 89 }, { 142, 1883, 23 }, { 34, 180, 1834 } };
            int v[12];                          /* main's, in its own range (0x18 bits 6:5) */
            csc_values(hdr_csc, v);
            for (int row = 0; row < 3; row++)
                for (int col = 0; col < 3; col++) {
                    long sum = 0;
                    for (int j = 0; j < 3; j++)
                        sum += (long)v[4 * row + j] * k[j][col];
                    int x = (int)((sum + 1024) / 2048) & 0x1FFF;
                    int reg = 2 * (4 * row + col);
                    c[reg] = (uint8_t)((c[reg] & 0xE0) | (x >> 8)), c[reg + 1] = (uint8_t)x;
                }
            c[0] |= 0x80;                       /* the matrix on */
        }
        csc_write(m, c);
        bad |= wr(m, 0x40, rd(m, 0x40) | 0x01);
        hdr_now = mode;
    } else if (!bad) {
        /* as it was before the first change */
        bad |= packet(p, 0xC0, hdr_slot, 31);
        bad |= wr(m, 0x40, (rd(m, 0x40) & ~0x01) | (hdr_en0 & 0x01));
        bad |= wr(m, 0x4A, r4a | 0x40) | wr(m, 0x56, hdr_avi[0]) | wr(m, 0x57, hdr_avi[1]) | wr(m, 0x4A, r4a & ~0x40);
        csc_write(m, hdr_csc);
        hdr_saved = 0, hdr_now = 0;
    }
    close(p);
    close(m);
    return !bad;
}

void tv_restore(void)
{
    if (hdr_saved)
        tv_hdr(0);
    if (!saved)
        return;
    saved = 0;
    int m = main_open();
    if (m < 0)
        return;
    int at = rd(m, 0x45), p = at < 0 ? -1 : bus_open(at >> 1), en = rd(m, 0x40);
    if (p >= 0 && en >= 0) {
        /* the two slots as they were (off, on any card seen), whatever main enabled meanwhile */
        wr(m, 0x40, (en & ~0x06) | (enables0 & 0x06));
        if (!(enables0 & 0x04))
            packet(p, 0xA0, NULL, 0);
        if (!(enables0 & 0x02))
            packet(p, 0xE0, NULL, 0);
    }
    if (p >= 0)
        close(p);
    close(m);
}

#else

int tv_range(int *min_hz, int *max_hz) { (void)min_hz, (void)max_hz; return 0; }
int tv_1080p(void) { return 0; }
int tv_range_now(int *min_hz, int *max_hz) { (void)min_hz, (void)max_hz; return -1; }
int tv_game_ok(void) { return 0; }
int tv_follow(int min_hz, int max_hz, int game) { (void)min_hz, (void)max_hz, (void)game; return 0; }
int tv_game(void) { return 0; }
void tv_restore(void) { }
int tv_hdr_ok(void) { return 0; }
int tv_hdr(int mode) { return !mode; }

#endif
