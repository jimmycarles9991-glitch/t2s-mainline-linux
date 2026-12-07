// Probe stub, C part. Freestanding, aligned accesses only, no libc.
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

#define FB_BASE   0xfa000000UL
#define FB_W      1080
#define FB_H      2400
#define FB_STRIDE 4320			/* bytes */
#ifndef REG_BIAS
#define REG_BIAS  0UL			/* test builds shift register reads into RAM */
#endif
#define PSTORE    0x8f000000UL
#define PSTORE_Z  0x20000UL		/* dmesg record zone (record-size) */

// struct probe, indices:
enum { X0, X1, X2, X3, CUREL, SCTLR, CNTFRQ, MPIDR, MIDR, PFR0, MMFR0, DAIF, VBAR, CTR, CNTVCT, BASE, NREG };

extern const u8 cfg[];			/* payload_off(8) delay_ms(4) flags(4) */

static const char names[NREG][14] = {	/* fixed-width, NOT a pointer table: keeps the image position independent */
	"x0", "x1", "x2", "x3", "CurrentEL", "SCTLR_EL1", "CNTFRQ_EL0", "MPIDR_EL1",
	"MIDR_EL1", "ID_AA64PFR0", "ID_AA64MMFR0", "DAIF", "VBAR_EL1", "CTR_EL0", "CNTVCT_EL0", "stub_base",
};

static const u8 font[17][8] = {	/* 8x8, LSB = leftmost pixel: 0-9 A-F ':' */
	{0x3E,0x63,0x73,0x7B,0x6F,0x67,0x3E,0x00}, {0x0C,0x0E,0x0C,0x0C,0x0C,0x0C,0x3F,0x00},
	{0x1E,0x33,0x30,0x1C,0x06,0x33,0x3F,0x00}, {0x1E,0x33,0x30,0x1C,0x30,0x33,0x1E,0x00},
	{0x38,0x3C,0x36,0x33,0x7F,0x30,0x78,0x00}, {0x3F,0x03,0x1F,0x30,0x30,0x33,0x1E,0x00},
	{0x1C,0x06,0x03,0x1F,0x33,0x33,0x1E,0x00}, {0x3F,0x33,0x30,0x18,0x0C,0x0C,0x0C,0x00},
	{0x1E,0x33,0x33,0x1E,0x33,0x33,0x1E,0x00}, {0x1E,0x33,0x33,0x3E,0x30,0x18,0x0E,0x00},
	{0x0C,0x1E,0x33,0x33,0x3F,0x33,0x33,0x00}, {0x3F,0x66,0x66,0x3E,0x66,0x66,0x3F,0x00},
	{0x3C,0x66,0x03,0x03,0x03,0x66,0x3C,0x00}, {0x1F,0x36,0x66,0x66,0x66,0x36,0x1F,0x00},
	{0x7F,0x46,0x16,0x1E,0x16,0x46,0x7F,0x00}, {0x7F,0x46,0x16,0x1E,0x16,0x06,0x0F,0x00},
	{0x00,0x0C,0x0C,0x00,0x00,0x0C,0x0C,0x00},
};

#define RD(name) ({ u64 _v; __asm__ volatile("mrs %0, " #name : "=r"(_v)); _v; })

static void clean(u64 addr, u64 len)	/* DC CIVAC range: pushes data out if caches are on */
{
	u64 ctr = RD(ctr_el0), line = 4UL << ((ctr >> 16) & 0xf);
	for (u64 a = addr & ~(line - 1); a < addr + len; a += line)
		__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static void put32(u64 addr, u32 v) { *(volatile u32 *)addr = v; }

static void rect(int x, int y, int w, int h, u32 c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			put32(FB_BASE + (u64)j * FB_STRIDE + (u64)i * 4, c);
}

static void glyph(int x, int y, int idx, int s, u32 fg, u32 bg)
{
	for (int r = 0; r < 8; r++)
		for (int c = 0; c < 8; c++) {
			u32 col = (font[idx][r] >> c) & 1 ? fg : bg;
			rect(x + c * s, y + r * s, s, s, col);
		}
}

static void hexrow(int row, int idx, u64 v)	/* "NN:" + 16 hex digits */
{
	int s = 4, y = 16 + row * 40, x = 16;
	glyph(x, y, idx >> 4, s, 0xffffffff, 0xff000000); x += 32;
	glyph(x, y, idx & 15, s, 0xffffffff, 0xff000000); x += 32;
	glyph(x, y, 16, s, 0xffffffff, 0xff000000); x += 32;
	for (int n = 15; n >= 0; n--, x += 32)
		glyph(x, y, (v >> (n * 4)) & 15, s, 0xffffffff, 0xff000000);
}

static int hex(u8 *p, u64 v, int digits)
{
	for (int i = 0; i < digits; i++)
		p[i] = "0123456789abcdef"[(v >> ((digits - 1 - i) * 4)) & 15];
	return digits;
}

static int str(u8 *p, const char *s)
{
	int n = 0;
	while (s[n]) { p[n] = (u8)s[n]; n++; }
	return n;
}


/* ---- display register probe (read-only). Addresses from the live DT + cal_2100 headers. ---- */
struct reg { char name[20]; u64 addr; u32 pre_ms; };	/* no pointers: stays position independent */
static const struct reg regs[] = {
	{ "DECON_VERSION",   0x19f00000UL, 0 },
	{ "GLOBAL_CON",      0x19f00020UL, 0 },
	{ "TRIG_CON",        0x19f00030UL, 0 },
	{ "HW_TE_CNT",       0x19f00038UL, 0 },
	{ "HW_TE_CNT_100MS", 0x19f00038UL, 100 },
	{ "SHD_REG_UP_REQ",  0x19f00050UL, 0 },
	{ "DATA_PATH_CON",   0x19f00200UL, 0 },
	{ "WIN13_CON_CHMAP", 0x19f3d000UL, 0 },
	{ "WIN13_FUNC_CON0", 0x19f1d004UL, 0 },
	{ "WIN13_START_POS", 0x19f1d00cUL, 0 },
	{ "WIN13_END_POS",   0x19f1d010UL, 0 },
	{ "DMA1_ENABLE",     0x19cb1000UL, 0 },
	{ "DMA1_IN_CTRL_0",  0x19cb1008UL, 0 },
	{ "DMA1_SRC_SIZE",   0x19cb1010UL, 0 },
	{ "DMA1_IMG_SIZE",   0x19cb1018UL, 0 },
	{ "DMA1_BASE_Y8",    0x19cb1040UL, 0 },
	{ "DMA1_STRIDE_0",   0x19cb1050UL, 0 },
	{ "DMA1_STRIDE_1",   0x19cb1054UL, 0 },
	{ "DMA1_SHD_BASE_Y8",0x19cb1440UL, 0 },
};
#define NREGS (sizeof(regs) / sizeof(regs[0]))

struct rec { u8 *d; int n; };

static void commit(struct rec *R)	/* publish what is written so far; sig last */
{
	put32(PSTORE + 4, 0);
	put32(PSTORE + 8, (u32)R->n);
	put32(PSTORE + 0, 0x43474244);
	clean(PSTORE, 12 + (u64)R->n);
}

static void wait_ms(u64 ms)	/* CNTVCT assumed 26 MHz; iteration cap in case it is frozen */
{
	u64 t0 = RD(cntvct_el0), ticks = ms * 26000UL;
	for (u64 it = 0; it < 400000000UL && RD(cntvct_el0) - t0 < ticks; it++)
		__asm__ volatile("nop");
}

static void probe_regs(struct rec *R)
{
	R->n += str(R->d + R->n, "regs begin\n");
	commit(R);
	for (unsigned i = 0; i < NREGS; i++) {
		if (regs[i].pre_ms)
			wait_ms(regs[i].pre_ms);
		R->n += str(R->d + R->n, regs[i].name);	/* marker BEFORE the read: if the CPU hangs, */
		R->n += str(R->d + R->n, "@");		/* the record ends at the register that did it */
		R->n += hex(R->d + R->n, regs[i].addr, 8);
		R->n += str(R->d + R->n, "=");
		commit(R);
		u32 v = *(volatile u32 *)(regs[i].addr + REG_BIAS);
		R->n += hex(R->d + R->n, v, 8);
		R->d[R->n++] = '\n';
		commit(R);
	}
	R->n += str(R->d + R->n, "regs done\n");
	commit(R);
}


#define DECON_MAIN  0x19f00000UL
#define DECON_WIN   0x19f10000UL	/* win_regs:    FUNC_CON0 etc, 0x1000 per window */
#define DECON_WCON  0x19f30000UL	/* wincon_regs: CON_WIN (chmap bits 7:4, EN bit 0) */
#define DMA1        0x19cb1000UL
#define TRIG_CON_A  (DECON_MAIN + 0x30)
#define HW_TRIG_MASK_DECON (1u << 4)

static u32 rd32(u64 a) { return *(volatile u32 *)(a + REG_BIAS); }
static void wr32(u64 a, u32 v) { *(volatile u32 *)(a + REG_BIAS) = v; }

static void line(struct rec *R, const char *name, u64 addr, int have_val, u32 v)
{
	R->n += str(R->d + R->n, name);
	R->n += str(R->d + R->n, "@");
	R->n += hex(R->d + R->n, addr, 8);
	R->n += str(R->d + R->n, "=");
	if (have_val) {
		R->n += hex(R->d + R->n, v, 8);
		R->d[R->n++] = '\n';
	}
	commit(R);
}

static void scan_windows(struct rec *R)
{
	R->n += str(R->d + R->n, "windows begin\n");
	commit(R);
	for (int w = 0; w < 16; w++) {
		char nm[16];
		int k = str((u8 *)nm, "WIN");
		nm[k++] = "0123456789abcdef"[w]; k += str((u8 *)nm + k, "_CON"); nm[k] = 0;
		u64 a = DECON_WCON + 0x1000UL * w;
		line(R, nm, a, 0, 0);			/* marker first */
		u32 con = rd32(a);
		R->n += hex(R->d + R->n, con, 8); R->d[R->n++] = '\n'; commit(R);
		if (con & 1) {				/* enabled: also read its geometry */
			static const u32 off[3] = { 0x04, 0x0c, 0x10 };
			static const char nn[3][11] = { ".FUNC_CON0", ".START_POS", ".END_POS" };
			for (int i = 0; i < 3; i++) {
				char n2[24]; int m = str((u8 *)n2, nm); m += str((u8 *)n2 + m, nn[i]); n2[m] = 0;
				u64 b = DECON_WIN + 0x1000UL * w + off[i];
				line(R, n2, b, 0, 0);
				R->n += hex(R->d + R->n, rd32(b), 8); R->d[R->n++] = '\n'; commit(R);
			}
		}
	}
	R->n += str(R->d + R->n, "windows done\n");
	commit(R);
}

static void snap(struct rec *R, const char *tag)
{
	R->n += str(R->d + R->n, tag); R->d[R->n++] = '\n';
	static const struct { char n[12]; u64 a; } t[] = {
		{ "TRIG_CON", DECON_MAIN + 0x30 }, { "GLOBAL_CON", DECON_MAIN + 0x20 },
		{ "HW_TE_CNT", DECON_MAIN + 0x38 }, { "SHD_UP_REQ", DECON_MAIN + 0x50 },
		{ "DMA1_IRQ", DMA1 + 0x04 }, { "DMA1_ENABLE", DMA1 + 0x00 } };
	for (int i = 0; i < 6; i++) {
		line(R, t[i].n, t[i].a, 0, 0);
		R->n += hex(R->d + R->n, rd32(t[i].a), 8); R->d[R->n++] = '\n'; commit(R);
	}
}

/* flags bit2: unmask DECON's HW trigger for the whole hold so TE edges send frames, then restore.
 * flags bit4 (with bit2): do NOT restore; for handing a kernel that has no display driver a live screen. */
static void trigger_test(struct rec *R, u64 hold_ms, int keep)
{
	u32 orig = rd32(TRIG_CON_A);
	snap(R, "trig test: before");
	line(R, "TRIG_CON.unmask", TRIG_CON_A, 0, 0);
	wr32(TRIG_CON_A, orig & ~HW_TRIG_MASK_DECON);
	R->n += hex(R->d + R->n, rd32(TRIG_CON_A), 8); R->d[R->n++] = '\n'; commit(R);
	wait_ms(hold_ms);
	snap(R, "trig test: after hold");
	if (keep) {				/* mainline hand-over: leave DECON unmasked so it keeps scanning out */
		R->n += str(R->d + R->n, "TRIG_CON left unmasked (keep)\n");
		commit(R);
		return;
	}
	wr32(TRIG_CON_A, orig);
	line(R, "TRIG_CON.restore", TRIG_CON_A, 0, 0);
	R->n += hex(R->d + R->n, rd32(TRIG_CON_A), 8); R->d[R->n++] = '\n'; commit(R);
}


/* ---- mainline hand-over (flags bit5): move the Image to a 2 MiB aligned address, DTB beyond it ---- */
static u64 ld64(const u8 *p) { return *(const volatile u64 *)p; }
static void flush_range(u64 a, u64 len)	/* DC CIVAC: safe on clean AND dirty lines */
{
	clean(a, len);
}
static void cpy(u64 dst, u64 src, u64 len)	/* 8-byte copies, volatile so the compiler cannot emit memmove */
{
	len = (len + 7) & ~7UL;
	if (dst <= src)
		for (u64 i = 0; i < len; i += 8) *(volatile u64 *)(dst + i) = *(volatile u64 *)(src + i);
	else
		for (u64 i = len; i; i -= 8) *(volatile u64 *)(dst + i - 8) = *(volatile u64 *)(src + i - 8);
}
static void put_line(struct rec *R, const char *name, u64 v)
{
	R->n += str(R->d + R->n, name); R->d[R->n++] = '=';
	R->n += hex(R->d + R->n, v, 16); R->d[R->n++] = '\n'; commit(R);
}
static void mainline_prep(struct rec *R, u64 base, u64 *out)
{
	u64 koff = *(const u64 *)(cfg + 0x10), doff = *(const u64 *)(cfg + 0x20);
	u64 ksz = *(const u32 *)(cfg + 0x18), dsz = *(const u32 *)(cfg + 0x1c);
	u64 src = base + koff;
	u64 text_off = ld64((const u8 *)src + 8), isz = ld64((const u8 *)src + 0x10);
	if (isz < ksz) isz = ksz + 0x1000000UL;		/* header image_size missing: guess generously */
	u64 dest = (base + 0x10000UL + 0x1fffffUL) & ~0x1fffffUL;	/* 2 MiB aligned, clear of the stub */
	u64 kdst = dest + text_off, kend = kdst + isz, dend = base + doff + dsz;
	u64 end = kend > dend ? kend : dend;
	u64 dtb = ((end + 0xffffUL) & ~0xffffUL) + 0x10000UL;	/* beyond source and destination images */
	put_line(R, "ml.src", src); put_line(R, "ml.kdst", kdst); put_line(R, "ml.kend", kend);
	put_line(R, "ml.dtb", dtb); put_line(R, "ml.dtbsz", dsz);
	flush_range(dtb, dsz + 64); flush_range(kdst, (ksz + 63) & ~63UL);
	cpy(dtb, base + doff, dsz);
	cpy(kdst, src, ksz);
	__asm__ volatile("dsb sy" ::: "memory");
	put_line(R, "ml.copied", 1);
	out[0] = kdst; out[1] = dtb;
}

extern const u8 vectors[];
static void cntfrq_test(struct rec *R)
{
        volatile u64 *x = (volatile u64 *)0x8f03e000UL;
        x[0] = 0; x[1] = 0; x[2] = 0;
        __asm__ volatile("adr x9, vectors\n msr vbar_el1, x9\n isb" ::: "x9", "memory");
        put_line(R, "t.CurrentEL", RD(CurrentEL));
        put_line(R, "t.PFR0", RD(id_aa64pfr0_el1));
        put_line(R, "t.cntfrq.before", RD(cntfrq_el0));
        __asm__ volatile("msr cntfrq_el0, %0\n isb" :: "r"(26000000UL) : "memory");
        put_line(R, "t.cntfrq.after", RD(cntfrq_el0));
        put_line(R, "t.exc.count", x[0]);
        put_line(R, "t.exc.esr", x[1]);
        put_line(R, "t.exc.elr", x[2]);
}

void probe(u64 *r, u64 base)
{
        /* native execution proof */
        put32(PSTORE + 0x1f0, 0x534e4154); /* "SNAT" */
        put32(PSTORE + 0x1f4, 0x45584543); /* "EXEC" */
        clean(PSTORE + 0x1f0, 8);

        /* NATIVE EXECUTION MARKER: 200x200 green square */
        volatile u32 *fb = (volatile u32 *)FB_BASE;
        for (u32 y = 0; y < 200; y++) {
                for (u32 x = 0; x < 200; x++)
                        fb[y * (FB_STRIDE / 4) + x] = 0xff00ff00;
        }
        clean(FB_BASE, 200ULL * FB_STRIDE);


	u64 delay_ms = *(const u32 *)(cfg + 8), flags = *(const u32 *)(cfg + 12);

	r[CUREL] = RD(CurrentEL);	r[SCTLR] = RD(sctlr_el1);	r[CNTFRQ] = RD(cntfrq_el0);
	r[MPIDR] = RD(mpidr_el1);	r[MIDR]  = RD(midr_el1);	r[PFR0]  = RD(id_aa64pfr0_el1);
	r[MMFR0] = RD(id_aa64mmfr0_el1); r[DAIF] = RD(daif);		r[VBAR]  = RD(vbar_el1);
	r[CTR]   = RD(ctr_el0);		r[CNTVCT] = RD(cntvct_el0);	r[BASE]  = base;

	/* --- pstore: one dmesg record at 0x8f000000 (persistent_ram_buffer: sig,start,size,data) --- */
	u8 *d = (u8 *)(PSTORE + 12);
	int n = str(d, "====0.0-D\ns21 probe stub\n");
	for (int i = 0; i < NREG; i++) {
		n += str(d + n, names[i]);
		n += str(d + n, "=");
		n += hex(d + n, r[i], 16);
		d[n++] = '\n';
	}
	struct rec R = { d, n };
	cntfrq_test(&R);
	commit(&R);
	if (!(flags & 2))
	{
		probe_regs(&R);		/* flags bit1: skip the register reads */
		scan_windows(&R);
	}


	/* --- framebuffer: R / G / B thirds (ABGR8888 words), then the register dump on top --- */
	if (!(flags & 1)) {
		u32 red = (flags & 8) ? 0xff0000ffu : 0xffff0000u, blu = (flags & 8) ? 0xffff0000u : 0xff0000ffu;
		rect(0, 0,    FB_W, 800, red);	/* red when the word order matches the flag */
		rect(0, 800,  FB_W, 800, 0xff00ff00);	/* green */
		rect(0, 1600, FB_W, 800, blu);	/* blue */
		for (int i = 0; i < NREG; i++)
			hexrow(i, i, r[i]);
		clean(FB_BASE, (u64)FB_STRIDE * FB_H);
	}

	/* --- hold for delay_ms (flags bit2: with the DECON trigger unmasked) --- */
	if (flags & 4)
		trigger_test(&R, delay_ms, (flags & 16) != 0);
	else
		wait_ms(delay_ms);

	if (flags & 32)
		mainline_prep(&R, base, r + 16);	/* r[16]=entry, r[17]=dtb */
}
