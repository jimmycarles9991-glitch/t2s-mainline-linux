/* PID 1 v3.6 for the S21+ first-light kernel (v3: USB gadget serial monitor, dmesg + UDC pages;
 * v3.5/3.6: the boot-setup page output is also appended to /bootlog; the monitor command 'l' prints /bootlog plus
 * the kernel log tail, so a PC-side logger that sends 'l' after connecting captures everything without photos.
 * Unknown input now prints '?' instead of the help text, so echoed garbage from the host does no harm).
 * v2 description follows. Freestanding aarch64, raw syscalls, no libc.
 * Mounts /proc, then cycles through pages on the framebuffer console (each page held ~20 s so it can be
 * filmed, screen cleared between pages): CPUs, memory map, interrupts, a watchdog counter check, SoC register
 * blocks. Register reads are READ-ONLY, one forked child per block so a bus fault kills only the child. */
typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned char u8;

#ifndef MEMPATH
#define MEMPATH "/dev/mem"
#endif
#ifndef CONPATH
#define CONPATH "/dev/console"
#endif
#ifndef PAGE_SECS
#define PAGE_SECS 20
#endif

#ifdef HOSTTEST
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/klog.h>
static long k_open(const char *p) { return open(p, O_RDWR); }
static long k_openro(const char *p) { return open(p, O_RDONLY); }
static long k_write(long fd, const char *b, u64 n) { return write(fd, b, n); }
static long k_read(long fd, char *b, u64 n) { return read(fd, b, n); }
static void k_close(long fd) { close(fd); }
static volatile u32 *k_mmap(long fd, u64 off) { void *p = mmap(0, 4096, PROT_READ, MAP_SHARED, fd, off); return p == MAP_FAILED ? 0 : p; }
static void k_sleep(u64 s) { (void)s; }
static long k_fork(void) { return fork(); }
static long k_wait(long pid, int *st) { return waitpid(pid, st, 0); }
static void k_exit(int c) { _exit(c); }
static void k_mount_proc(void) { }
static long k_mount(const char *s, const char *d, const char *t) { return mount(s, d, t, 0, 0); }
static long k_openx(const char *p, long fl) { return open(p, fl); }
static long k_openc(const char *p) { return open(p, O_WRONLY | O_CREAT | O_APPEND, 0600); }
static volatile u32 *k_mmap_rw(long fd, u64 off) { void *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off); return p == MAP_FAILED ? 0 : p; }
static long k_klog(char *b, u64 n) { return klogctl(3, b, (int)n); }
static void *k_anon(u64 len) { void *p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); return p == MAP_FAILED ? 0 : p; }
static void k_unmap(void *p, u64 len) { munmap(p, len); }
static long k_pread(long fd, void *b, u64 n, u64 off) { return pread(fd, b, n, off); }
static long sc(long n, long a, long b, long c, long d, long e) { (void)n;(void)a;(void)b;(void)c;(void)d;(void)e; return -1; }
static volatile u32 *k_mmap_len(long fd, u64 off, u64 len) { (void)fd;(void)off;(void)len; return 0; }
static long k_execve(const char *p, char *const a[], char *const e[]) { (void)p;(void)a;(void)e; return -1; }
#else
static long sc(long n, long a, long b, long c, long d, long e)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
	return x0;
}
static long k_open(const char *p) { return sc(56, -100, (long)p, 2, 0, 0); }
static long k_openro(const char *p) { return sc(56, -100, (long)p, 0, 0, 0); }
static long k_write(long fd, const char *b, u64 n) { return sc(64, fd, (long)b, (long)n, 0, 0); }
static long k_read(long fd, char *b, u64 n) { return sc(63, fd, (long)b, (long)n, 0, 0); }
static void k_close(long fd) { sc(57, fd, 0, 0, 0, 0); }
static volatile u32 *k_mmap(long fd, u64 off)
{
	register long x8 __asm__("x8") = 222;
	register long x0 __asm__("x0") = 0, x1 __asm__("x1") = 4096, x2 __asm__("x2") = 1;
	register long x3 __asm__("x3") = 1, x4 __asm__("x4") = fd, x5 __asm__("x5") = (long)off;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return (u64)x0 > (u64)-4096L ? 0 : (volatile u32 *)x0;
}
static void k_sleep(u64 s) { u64 ts[2] = { s, 0 }; sc(101, (long)ts, 0, 0, 0, 0); }
static long k_fork(void) { return sc(220, 17, 0, 0, 0, 0); }
static long k_wait(long pid, int *st) { return sc(260, pid, (long)st, 0, 0, 0); }
static void k_exit(int c) { sc(93, c, 0, 0, 0, 0); for (;;) ; }
static long k_mount(const char *s, const char *d, const char *t) { return sc(40, (long)s, (long)d, (long)t, 0, 0); }   /* mount(2) */
static void k_mount_proc(void) { k_mount("proc", "/proc", "proc"); }
static long k_openx(const char *p, long fl) { return sc(56, -100, (long)p, fl, 0, 0); }
static long k_openc(const char *p) { return sc(56, -100, (long)p, 0x441 /* O_WRONLY|O_CREAT|O_APPEND */, 0600, 0); }
static volatile u32 *k_mmap_rw(long fd, u64 off)
{
	register long x8 __asm__("x8") = 222;
	register long x0 __asm__("x0") = 0, x1 __asm__("x1") = 4096, x2 __asm__("x2") = 3;
	register long x3 __asm__("x3") = 1, x4 __asm__("x4") = fd, x5 __asm__("x5") = (long)off;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return (u64)x0 > (u64)-4096L ? 0 : (volatile u32 *)x0;
}
static long k_klog(char *b, u64 n) { return sc(116, 3, (long)b, (long)n, 0, 0); }   /* syslog(READ_ALL) */
static void *k_anon(u64 len)
{
	register long x8 __asm__("x8") = 222;   /* mmap(0, len, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0) - x5 (offset) must be set */
	register long x0 __asm__("x0") = 0, x1 __asm__("x1") = (long)len, x2 __asm__("x2") = 3;
	register long x3 __asm__("x3") = 0x22, x4 __asm__("x4") = -1, x5 __asm__("x5") = 0;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return (x0 < 0 && x0 > -4096) ? 0 : (void *)x0;
}
static void k_unmap(void *p, u64 len) { sc(215, (long)p, (long)len, 0, 0, 0); }
static long k_pread(long fd, void *b, u64 n, u64 off) { return sc(67, fd, (long)b, (long)n, (long)off, 0); }
static long k_execve(const char *p, char *const a[], char *const e[]) { return sc(221, (long)p, (long)a, (long)e, 0, 0); }
static volatile u32 *k_mmap_len(long fd, u64 off, u64 len)
{
	register long x8 __asm__("x8") = 222;
	register long x0 __asm__("x0") = 0, x1 __asm__("x1") = (long)len, x2 __asm__("x2") = 3;
	register long x3 __asm__("x3") = 1, x4 __asm__("x4") = fd, x5 __asm__("x5") = (long)off;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
	return (u64)x0 > (u64)-4096L ? 0 : (volatile u32 *)x0;
}
#endif

static long con = -1;
static long memfd = -1;   /* v5.0: /dev/mem opened once by pid 1; survives switch_root deleting the initramfs /dev/mem node */
static long memopen(long fl) { return memfd >= 0 ? memfd : k_openx(MEMPATH, fl); }
static long logfd = -1;   /* /bootlog while the boot-setup page runs (inherited by forked children) */
static void outn(const char *s, u64 n) { if (con >= 0 && n) k_write(con, s, n); if (logfd >= 0 && n) k_write(logfd, s, n); }
static void out(const char *s) { u64 n = 0; while (s[n]) n++; outn(s, n); }
static void hex(u64 v, int digits)
{
	char b[20]; int i;
	for (i = 0; i < digits; i++) b[i] = "0123456789abcdef"[(v >> (4 * (digits - 1 - i))) & 15];
	b[digits] = 0; out(b);
}
static void dec(u64 v)
{
	char b[24]; int i = 23; b[i] = 0;
	do { b[--i] = '0' + v % 10; v /= 10; } while (v);
	out(b + i);
}
static void page(const char *title)
{
	out("\033[2J\033[H=== "); out(title); out(" ===\n");
}
static char *bb_env[] = { "PATH=/bin:/sbin", 0 };

/* v5.0: /go is created by /rootfs.sh once the Arch tarball is unpacked into /newroot: pid 1 then execs busybox switch_root. */
static void check_go(void)
{
	long fd = k_openro("/go");
	if (fd < 0) return;
	k_close(fd);
	out("\n== /go found: switch_root /newroot /sbin/init\n");
	static char *a[] = { "switch_root", "/newroot", "/sbin/init", 0 };
	k_execve("/bin/busybox", a, bb_env);
	out("switch_root exec failed\n");
}
static void hold(void) { for (u64 i = 0; i < PAGE_SECS; i++) { k_sleep(1); check_go(); } }

static char buf[16384];
static void show_file(const char *path, int maxlines)
{
	long fd = k_openro(path); u64 n = 0; long r;
	out("-- "); out(path); out("\n");
	if (fd < 0) { out("  (open failed)\n"); return; }
	while (n < sizeof buf && (r = k_read(fd, buf + n, sizeof buf - n)) > 0) n += r;
	k_close(fd);
	u64 end = 0; int lines = 0;
	while (end < n && lines < maxlines) { if (buf[end] == '\n') lines++; end++; }
	outn(buf, end);
	if (end < n) out("  ... (truncated)\n");
}

struct reg { const char *name; u64 base; u32 start, end; };
static void probe_regs(const struct reg *r, int count)
{
	for (int i = 0; i < count; i++, r++) {
		out("\n"); out(r->name); out(" @0x"); hex(r->base, 8); out("\n");
		long pid = k_fork();
		if (pid == 0) {
			long fd = memopen(2 | 0x101000);
			volatile u32 *p = fd < 0 ? 0 : k_mmap(fd, r->base);
			if (!p) { out("  open/mmap failed\n"); k_exit(2); }
			for (u32 o = r->start; o < r->end; o += 4) {
				out("  +"); hex(o, 3); out(" = ");
				u32 v = p[o / 4]; hex(v, 8); out("\n");
			}
			k_exit(0);
		}
		int st = 0; k_wait(pid, &st);
		if (st & 0x7f) { out("  -> child killed by signal "); dec(st & 0x7f); out(" (7=SIGBUS 11=SEGV)\n"); }
		k_sleep(1);
	}
}

static void wdt_page(void)
{
	/* WTCON/WTDAT/WTCNT at +0/+4/+8, six samples 2 s apart. +0xc faulted last time, so it is not touched. */
	static const struct { const char *n; u64 b; } w[] = { { "WDT cl0", 0x10050000 }, { "WDT cl1", 0x10060000 } };
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		for (int i = 0; i < 2; i++) {
			volatile u32 *p = fd < 0 ? 0 : k_mmap(fd, w[i].b);
			if (!p) { out(w[i].n); out(": mmap failed\n"); continue; }
			out("\n"); out(w[i].n); out(" @0x"); hex(w[i].b, 8); out("   WTCON    WTDAT    WTCNT\n");
			for (int s = 0; s < 6; s++) {
				out("  t+"); dec(s * 2); out("s  ");
				u32 a = p[0]; hex(a, 8); out(" ");
				u32 b = p[1]; hex(b, 8); out(" ");
				u32 c = p[2]; hex(c, 8); out("\n");
				k_sleep(2);
			}
		}
		k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("  -> child killed by signal "); dec(st & 0x7f); out("\n"); }
}


/* ---- dmesg tail (the console is cleared between pages, so show the log on its own page) ---- */
static char kbuf[32768];
static void dmesg_tail(int maxlines)
{
	long n = k_klog(kbuf, sizeof kbuf);
	if (n <= 0) { out("  (syslog read failed)\n"); return; }
	long p = n; int lines = 0;
	while (p > 0 && lines <= maxlines) { p--; if (kbuf[p] == '\n') lines++; }
	if (lines > maxlines) p++;
	outn(kbuf + p, n - p);
}

/* ---- USB serial monitor on /d/ttyGS0 (runs in its own forked process; con points at the tty there) ---- */
static int is_ws(char c) { return c == ' ' || c == '\t'; }
static u64 parse_hex(const char **pp, int *ok)
{
	const char *s = *pp; u64 v = 0; int n = 0;
	while (is_ws(*s)) s++;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
	for (;; s++, n++) {
		char c = *s; int d;
		if (c >= '0' && c <= '9') d = c - '0';
		else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
		else break;
		v = v * 16 + d;
	}
	*ok = n > 0; *pp = s; return v;
}
/* one register access per forked child so a bus fault only kills the child */
static void mon_rw(u64 addr, u32 cnt, int write, u32 val)
{
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		u64 base = addr & ~0xfffUL; u32 off = addr & 0xfff;
		volatile u32 *p = fd < 0 ? 0 : (write ? k_mmap_rw(fd, base) : k_mmap(fd, base));
		if (!p) { out("mmap failed\n"); k_exit(2); }
		if (write) { p[off / 4] = val; out("ok\n"); k_exit(0); }
		for (u32 i = 0; i < cnt && off + 4 * i < 0x1000; i++) {
			if (i % 4 == 0) { if (i) out("\n"); hex(addr + 4 * i, 9); out(":"); }
			out(" "); hex(p[off / 4 + i], 8);
		}
		out("\n"); k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("bus fault / signal "); dec(st & 0x7f); out("\n"); }
}

/* v5.0 (v3.8: raw mmap fixed to pass x5; v5.0: window table covers both DRAM ranges, so the high banks show up): 'm [MiB]' - touch every page the allocator hands out, write an address-derived pattern, verify it, and
 * (when /proc/self/pagemap works) print which 64 MiB physical windows were actually covered. Chunks of 32 MiB,
 * a progress line per chunk, so after an SError/reset the last printed line (and the ramoops console) shows how
 * far it got. Runs in a forked child. Default 1100 MiB (free is ~1.4 GB on stage a). */
#define MT_CHUNK (32UL << 20)
static void memtest(u64 mib)
{
	static u32 win[128];                 /* 64 MiB windows: 0..31 = 0x80000000-0xffffffff, 32..127 = 0x880000000-0x9ffffffff */
	if (k_fork() != 0) { int st; k_wait(-1, &st); return; }
	long pm = k_openro("/proc/self/pagemap");
	if (pm < 0) out("no /proc/self/pagemap: test runs, coverage not reported\n");
	u64 bad = 0, pages = 0, nopfn = 0, outside = 0;
	for (u64 done = 0; done < mib; done += 32) {
		volatile u64 *p = k_anon(MT_CHUNK);
		if (!p) { out("mmap failed (ENOMEM or limit) after "); dec(done); out(" MiB\n"); break; }
		u64 n = MT_CHUNK / 8;
		for (u64 i = 0; i < n; i++) p[i] = ((u64)(p + i) * 0x9e3779b97f4a7c15UL) ^ (done << 20);
		for (u64 i = 0; i < n; i++) {
			if (p[i] != (((u64)(p + i) * 0x9e3779b97f4a7c15UL) ^ (done << 20))) { if (!bad++) { out("MISMATCH at chunk "); dec(done); out(" off "); hex(i * 8, 8); out("\n"); } }
		}
		for (u64 i = 0; i < n; i++) p[i] = ~p[i];          /* second pass: write the inverse and re-read */
		for (u64 i = 0; i < n; i++) {
			if (p[i] != ~(((u64)(p + i) * 0x9e3779b97f4a7c15UL) ^ (done << 20))) { if (!bad++) { out("MISMATCH(inv) at chunk "); dec(done); out(" off "); hex(i * 8, 8); out("\n"); } }
		}
		if (pm >= 0) {
			for (u64 pg = 0; pg < MT_CHUNK / 4096; pg++) {
				u64 e = 0;
				if (k_pread(pm, &e, 8, (((u64)p + pg * 4096) >> 12) * 8) != 8 || !(e >> 63)) { nopfn++; continue; }
				u64 pa = (e & ((1UL << 55) - 1)) << 12;
				if (!pa) { nopfn++; continue; }
				if (pa >= 0x80000000UL && pa < 0x100000000UL) win[(pa - 0x80000000UL) >> 26]++;
				else if (pa >= 0x880000000UL && pa < 0xa00000000UL) win[32 + ((pa - 0x880000000UL) >> 26)]++;
				else outside++;
			}
		}
		pages += MT_CHUNK / 4096;
		out("ok "); dec(done + 32); out(" MiB\n");
		/* chunks stay mapped on purpose: the next one must come from different pages */
	}
	out("pages tested "); dec(pages); out(", mismatches "); dec(bad); out("\n");
	if (pm >= 0) {
		out("physical 64 MiB windows hit (start: pages):\n");
		for (u64 w = 0; w < 128; w++) if (win[w]) { hex(w < 32 ? 0x80000000UL + (w << 26) : 0x880000000UL + ((w - 32) << 26), 10); out(": "); dec(win[w]); out("\n"); }
		out("pages without a readable PFN: "); dec(nopfn); out("\n");
		out("pages outside the two DRAM ranges: "); dec(outside); out("\n");
	}
	out("memtest done\n");
	k_exit(bad ? 1 : 0);
}


/* v5.0: UFS DMA test. LK left the controller up (HCE=1, link trained), so we only swap in our own 1-slot transfer
 * list in the no-map scratch RAM (DTS ufs-dma@a8000000) and run a NOP OUT, then READ(10) of LBA 0-1 on LUN 0.
 * NOP OUT proves the controller can DMA-read the descriptors and DMA-write the response; READ proves data DMA.
 * Nothing is ever written to the flash. If the S2MPU/hypervisor blocks the access the SoC may reset: the last
 * line printed says how far it got. */
#define UFS_BASE   0x13100000UL
#define DMA_BASE   0xa8000000UL
static u32 be32(u32 v) { return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24); }
static void dump_bytes(const volatile u8 *p, u32 n)
{
	for (u32 i = 0; i < n; i++) { if (i && i % 16 == 0) out("\n"); hex(p[i], 2); out(" "); }
	out("\n");
}
static int ufs_cmd(volatile u32 *ufs, volatile u32 *vs, volatile u32 *mem, int nop, u64 dmab, u32 lba, u32 nblk)
{
	volatile u32 *utrd = mem;                 /* page 0: UTRL, slot 0 (1 KiB aligned) */
	volatile u32 *ucd  = mem + 1024;          /* page 1: UCD (128 B aligned) */
	volatile u8  *ucdb = (volatile u8 *)ucd;
	u64 ucd_pa = dmab + 0x1000, buf_pa = dmab + 0x2000;
	u32 i;
	for (i = 0; i < 8; i++) utrd[i] = 0;
	for (i = 0; i < 0x400; i++) ucd[i] = 0;
	if (nop) {
		ucdb[0] = 0x00;                         /* NOP OUT */
		ucdb[3] = 1;                            /* task tag */
		utrd[0] = (1u << 28) | (1u << 24);      /* UFS storage cmd, no data, interrupt */
		vs[0x40 / 4] &= ~1u;                    /* v5.0: HCI_UTRL_NEXUS_TYPE bit0 = 0: device-management request (ufs-exynos.c setup_xfer_req) */
	} else {
		ucdb[0] = 0x01; ucdb[1] = 0x40;         /* COMMAND UPIU, read */
		ucdb[2] = 0;                            /* LUN 0 */
		ucdb[3] = 2;                            /* task tag */
		*(volatile u32 *)(ucdb + 12) = be32(nblk * 4096);   /* expected data length (assumes 4 KiB blocks) */
		ucdb[16] = 0x28;                        /* READ(10) */
		ucdb[18] = lba >> 24; ucdb[19] = lba >> 16; ucdb[20] = lba >> 8; ucdb[21] = lba;   /* bytewise: +18 is unaligned, Device memory faults */
		vs[0x40 / 4] |= 1u;                     /* NEXUS_TYPE bit0 = 1: SCSI command */
		ucdb[23] = (u8)nblk;                    /* transfer length (BE16 low byte) */
		utrd[0] = (1u << 28) | (2u << 25) | (1u << 24);     /* device-to-host */
		/* PRDT at UCD+0x600: one entry, byte-granular count-1 */
		volatile u32 *prd = ucd + 0x600 / 4;
		prd[0] = (u32)buf_pa; prd[1] = (u32)(buf_pa >> 32); prd[2] = 0; prd[3] = nblk * 4096 - 1;
	}
	utrd[2] = 0x0f;                           /* OCS = invalid until the controller overwrites it */
	utrd[4] = (u32)ucd_pa; utrd[5] = (u32)(ucd_pa >> 32);
	utrd[6] = (0x200u << 16) | 0x200u;        /* v5.0: UFSHCD_QUIRK_PRDT_BYTE_GRAN (Exynos): response offset|length in BYTES (UCD+0x200) */
	utrd[7] = (0x600u << 16) | (nop ? 0u : 1u);            /* PRDT offset in BYTES (high) | entry count (low) */
	__asm__ volatile("dsb sy" ::: "memory");
	out("  IS="); hex(ufs[0x20 / 4], 8); out(" HCS="); hex(ufs[0x30 / 4], 8); out(" NEXUS="); hex(vs[0x40 / 4], 8); out("\n  RSR=0 base="); hex(dmab, 9); out("\n");
	ufs[0x5c / 4] = ~1u;                      /* UTRLCLR: drop a stuck slot 0 from an earlier failed request */
	for (i = 0; i < 100000 && (ufs[0x58 / 4] & 1); i++) ;
	ufs[0x60 / 4] = 0;
	ufs[0x50 / 4] = (u32)dmab; ufs[0x54 / 4] = (u32)(dmab >> 32);
	ufs[0x60 / 4] = 1;
	ufs[0x20 / 4] = ufs[0x20 / 4];            /* clear IS (write-1-to-clear) */
	out("  doorbell...\n");
	ufs[0x58 / 4] = 1;
	for (i = 0; i < 2000000; i++) { if (!(ufs[0x58 / 4] & 1)) break; }
	out("  HCS="); hex(ufs[0x30 / 4], 8); out(" DBR="); hex(ufs[0x58 / 4], 8); out(" IS="); hex(ufs[0x20 / 4], 8); out(" OCS="); hex(utrd[2] & 0xff, 2); out("\n");
	out("  response UPIU: "); dump_bytes((volatile u8 *)ucd + 0x200, 16);
	return (ufs[0x58 / 4] & 1) ? -1 : (int)(utrd[2] & 0xff);
}
static void ufs_dma_test(u64 dmab)
{
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		volatile u32 *ufs = fd < 0 ? 0 : k_mmap_rw(fd, UFS_BASE);
		volatile u32 *mem = fd < 0 ? 0 : k_mmap_len(fd, dmab, 0x4000);
		volatile u32 *vsp = fd < 0 ? 0 : k_mmap_rw(fd, 0x13101000);
		volatile u32 *vs = vsp ? vsp + 0x100 / 4 : 0;   /* vs_hci @13101100 */
		if (!ufs || !mem || !vs) { out("mmap failed\n"); k_exit(2); }
		out("-- UFS DMA test, scratch at "); hex(dmab, 9); out("\n");
		out("NOP OUT:\n");
		int r = ufs_cmd(ufs, vs, mem, 1, dmab, 0, 0);
		out(r == 0 ? "NOP OUT OK (descriptor + response DMA work)\n" : "NOP OUT FAILED\n");
		if (r == 0) {
			out("READ(10) LBA0-1, LUN0:\n");
			r = ufs_cmd(ufs, vs, mem, 0, dmab, 0, 2);
			if (r == 0) {
				out("LBA0:\n"); dump_bytes((volatile u8 *)mem + 0x2000, 32);
				out("LBA1 (GPT header = 'EFI PART' if 4 KiB blocks):\n"); dump_bytes((volatile u8 *)mem + 0x3000, 16);
				out("READ OK (data DMA works)\n");
			} else out("READ FAILED\n");
		}
		vs[0x40 / 4] = 0xffffffff;                /* restore LK's nexus mask */
		out("-- UFS DMA test done\n");
		k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("bus fault / signal "); dec(st & 0x7f); out("\n"); }
}
static void mon_line(const char *l);
/* v5.0: 'f' = UFS/PMU probe, ordered safest-first. Each read is its own forked child and the address is printed
 * before the read, so the last line on serial (or in ramoops) names the register that faulted. */
static void ufs_probe(void)
{
	out("-- UFS probe (safe first; last line printed = faulting reg)\n");
	out("PMU ufs-phy-iso @15860728, tcxo-con @15863e10\n");
	mon_rw(0x15860728, 1, 0, 0); mon_rw(0x15863e10, 1, 0, 0);
	out("sysreg ufs-iocc @11020700\n"); mon_rw(0x11020700, 1, 0, 0);
	out("std HCI CAP VER (00,08) / HCS (30) / HCE (34)\n");
	mon_rw(0x13100000, 1, 0, 0); mon_rw(0x13100008, 1, 0, 0);
	mon_rw(0x13100030, 1, 0, 0); mon_rw(0x13100034, 1, 0, 0);
	out("vs HCI (13101100): CLKSTOP_CTRL b0, FORCE_HCS b4, ACG fc\n");
	mon_rw(0x131011b0, 1, 0, 0); mon_rw(0x131011b4, 1, 0, 0); mon_rw(0x131011fc, 1, 0, 0);
	out("UTRL regs: IS 20, IE 24, UTRLBASE 50/54, DBR 58, CLR 5c, RSR 60 (UFSP 132a0000 skipped: it hangs the SoC)\n");
	mon_rw(0x13100020, 2, 0, 0); mon_rw(0x13100050, 4, 0, 0); mon_rw(0x13100060, 1, 0, 0);
	out("UniPro (13180000) first 4 words\n"); mon_rw(0x13180000, 4, 0, 0);
	out("-- UFS probe done (PMA/cport skipped: PMA needs MPHY_APBCLK_STOP cleared)\n");
}

/* v5.0: USB Ethernet. usb0 gets 10.21.0.2/24 and a TCP listener on 2323 gives the same monitor over the network.
 * No auth: it is only reachable over the USB cable. */
static long k_sock(long d, long t) { return sc(198, d, t, 0, 0, 0); }
static long k_ioctl(long fd, long rq, void *a) { return sc(29, fd, rq, (long)a, 0, 0); }
static int net_up(void)
{
	struct { char n[16]; unsigned short fam; unsigned short port; u32 addr; char pad[16]; } ia;
	struct { char n[16]; short flags; char pad[22]; } fl;
	long s = k_sock(2, 2); long i;
	if (s < 0) return -1;
	for (i = 0; i < (long)sizeof ia; i++) ((char *)&ia)[i] = 0;
	for (i = 0; i < (long)sizeof fl; i++) ((char *)&fl)[i] = 0;
	ia.n[0]='u'; ia.n[1]='s'; ia.n[2]='b'; ia.n[3]='0'; ia.fam = 2;
	ia.addr = 0x0200150a;                      /* 10.21.0.2: bytes 0a 15 00 02 stored little-endian */
	long r1 = k_ioctl(s, 0x8916, &ia);
	ia.addr = 0x00ffffff;                      /* 255.255.255.0 */
	k_ioctl(s, 0x891c, &ia);
	fl.n[0]='u'; fl.n[1]='s'; fl.n[2]='b'; fl.n[3]='0'; fl.flags = 0x1 | 0x40;   /* IFF_UP|IFF_RUNNING */
	k_ioctl(s, 0x8914, &fl);
	k_close(s);
	return r1 < 0 ? -1 : 0;
}
static void net_server(void)
{
	struct { unsigned short fam; unsigned short port; u32 addr; char pad[8]; } sa;
	static char line[160];
	long ls, i, one = 1;
	for (;;) {
		ls = k_sock(2, 1);
		if (ls < 0) { k_sleep(2); continue; }
		sc(208, ls, 1, 2, (long)&one, 4);          /* SO_REUSEADDR */
		for (i = 0; i < (long)sizeof sa; i++) ((char *)&sa)[i] = 0;
		sa.fam = 2; sa.port = 0x1309;              /* 2323 big-endian */
		if (sc(200, ls, (long)&sa, sizeof sa, 0, 0) < 0 || sc(201, ls, 2, 0, 0, 0) < 0) { k_close(ls); k_sleep(2); continue; }
		for (;;) {
			long fd = sc(202, ls, 0, 0, 0, 0);
			if (fd < 0) break;
			sc(260, -1, 0, 1, 0, 0);                  /* reap finished sessions (wait4 WNOHANG) */
			if (k_fork() != 0) { k_close(fd); continue; }   /* v5.0: a stale client can no longer block the listener */
			k_close(ls);
			con = fd;
			out("\nS21+ monitor v5.0 over TCP (h = help)\n> ");
			u64 n = 0; char ch;
			for (;;) {
				long r = k_read(fd, &ch, 1);
				if (r <= 0) break;
				if (ch == '\r' || ch == '\n') { line[n] = 0; if (n) mon_line(line); n = 0; out("> "); }
				else if (n < sizeof line - 1) line[n++] = ch;
			}
			k_close(fd);
			k_exit(0);
		}
		k_close(ls);
	}
}
static void phy_full(void);
static void wdt_stop(void);
static void mon_line(const char *l)
{
	int ok; const char *p = l;
	while (is_ws(*p)) p++;
	char c = *p; if (c) p++;
	if (c == 'r') {
		u64 a = parse_hex(&p, &ok); if (!ok) { out("usage: r ADDR [NWORDS]\n"); return; }
		u64 n = parse_hex(&p, &ok); if (!ok || n > 64) n = ok ? 64 : 1;
		mon_rw(a, (u32)n, 0, 0);
	} else if (c == 'w') {
		u64 a = parse_hex(&p, &ok); if (!ok) goto uw;
		u64 v = parse_hex(&p, &ok); if (!ok) goto uw;
		mon_rw(a, 0, 1, (u32)v); return;
uw:		out("usage: w ADDR VALUE\n");
	} else if (c == 'k') {
		dmesg_tail(60);
	} else if (c == 'c') {
		while (is_ws(*p)) p++;
		if (*p) show_file(p, 200); else out("usage: c PATH\n");
	} else if (c == 'x') {
		wdt_stop();
	} else if (c == 'l') {
		out("--- boot setup (/bootlog)\n"); show_file("/bootlog", 200);
		out("--- kernel log tail\n"); dmesg_tail(400);
		out("--- end log\n");
	} else if (c == 'm') {
		u64 mib = 1100; { u64 v = 0; int any = 0; while (is_ws(*p)) p++; while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); any = 1; } if (any && v) mib = v; }
		show_file("/proc/meminfo", 3);
		memtest(mib);
		show_file("/proc/meminfo", 3);
	} else if (c == 'p') {
		phy_full();
	} else if (c == 'u') {
		show_file("/sys/class/udc/10e00000.usb/state", 1);
		mon_rw(0x10e0c110, 4, 0, 0);   /* GCTL GEVTEN GSTS GUCTL1 */
		mon_rw(0x10e0c200, 1, 0, 0);   /* GUSB2PHYCFG */
		mon_rw(0x10e0c700, 5, 0, 0);   /* DCFG DCTL DEVTEN DSTS DGCMD */
	} else if (c == 'f') {
		ufs_probe();
	} else if (c == 'd') {
		u64 a = parse_hex(&p, &ok); ufs_dma_test(ok ? a : DMA_BASE);
	} else if (c == 'n') {
		show_file("/proc/net/dev", 10);
	} else if (c == 'h' || c == '?') {
		out("r ADDR [N]  read N u32 (<=64, one page)\nw ADDR VAL   write u32\nl  boot setup + full kernel log\nk  dmesg tail\nm [MiB]  memory test over free RAM (decimal, default 1100)\nc PATH  cat file\nu  USB/DWC3 state\nf  UFS/PMU register probe\nd [ADDR]  UFS DMA test: NOP OUT + READ LBA0-1 (default scratch a8000000, may reset SoC)\nn  /proc/net/dev\np  full Samsung PHY enable (drops USB link!)\nx  stop watchdogs\n");
	} else if (c) {
		out("?\n");
	}
}
static void monitor(void)
{
	static char line[160];
	for (;;) {
		long fd = k_openx("/d/ttyGS0", 2 | 0x100 /* O_RDWR|O_NOCTTY */);
		if (fd < 0) { k_sleep(1); continue; }
		con = fd;
		out("\nS21+ monitor v5.0 (h = help, l = full log)\n> ");
		u64 n = 0; char ch;
		for (;;) {
			long r = k_read(fd, &ch, 1);
			if (r <= 0) break;
			if (ch == '\r' || ch == '\n') {
				line[n] = 0; mon_line(line); n = 0; out("> ");
			} else if (n < sizeof line - 1) line[n++] = ch;
		}
		k_close(fd); con = -1; k_sleep(1);
	}
}

static const struct reg blocks_usb[] = {
	{ "DWC3 GCTL/GEVTEN/GSTS/GUCTL1",    0x10e0c000, 0x110, 0x120 },
	{ "DWC3 GUSB2PHYCFG",                0x10e0c000, 0x200, 0x204 },
	{ "DWC3 DCFG/DCTL/DEVTEN/DSTS/DGCMD", 0x10e0c000, 0x700, 0x714 },
	{ "USB PHY ctl (0x00-0x60)",         0x10c00000, 0x000, 0x060 },
};

/* v3.2: PHY power-up experiment, Exynos850-style layout (photo-confirmed hints: PHY+0x54 = 15003300 has
 * COMMONONN|EN_UTMISUSPEND, PHY+0x5c = 03000000 has SIDDQ bit24 SET = analog PHY powered down).
 * Steps: LINKCTRL(+04)|=bit8 FORCE_QACT; HSP_TEST(+5c) &= ~bit24 SIDDQ; UTMI(+50)|=0x30 BVALID/VBUSVALID;
 * HSP(+54)|=0x3000 VBUSVLDEXT/SEL; then DWC3 DCTL(+0x704) run/stop toggle. DSTS(0x10e0c70c)[21:18]: 4=disconnected.
 * All in a child so a bus fault kills only it. */
#define LS(dw) dec(((dw)[0x70c / 4] >> 18) & 15)
static void vbus_page(void)
{
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		volatile u32 *phy = fd < 0 ? 0 : k_mmap_rw(fd, 0x10c00000);
		volatile u32 *dw = fd < 0 ? 0 : k_mmap_rw(fd, 0x10e0c000);
		if (!phy || !dw) { out("mmap failed\n"); k_exit(2); }
		out("step           +04      +50      +54      +5c      DCTL     DSTS     linkst(4=disc)\n");
#define ROW(n) do { out(n); out("  "); hex(phy[1], 8); out(" "); hex(phy[0x50 / 4], 8); out(" "); hex(phy[0x54 / 4], 8); out(" "); \
	hex(phy[0x5c / 4], 8); out(" "); hex(dw[0x704 / 4], 8); out(" "); hex(dw[0x70c / 4], 8); out(" "); LS(dw); out("\n"); } while (0)
		ROW("start        ");
		phy[1] |= 1u << 8;                 ROW("QACT         ");
		phy[0x5c / 4] &= ~(1u << 24);      k_sleep(1); ROW("SIDDQ off    ");
		phy[0x50 / 4] |= 0x30;             ROW("UTMI|=0x30   ");
		phy[0x54 / 4] |= 0x3000;           k_sleep(1); ROW("HSP|=0x3000  ");
		dw[0x704 / 4] &= ~0x80000000u;     k_sleep(1); ROW("RUN off      ");
		dw[0x704 / 4] |= 0x80000000u;      k_sleep(2); ROW("RUN on       ");
		k_sleep(3);                         ROW("+3 s         ");
		show_file("/sys/class/udc/10e00000.usb/state", 1);
		out("now check the PC (lsusb / dmesg). Replug the cable if nothing.\n");
		k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("  -> child killed by signal "); dec(st & 0x7f); out("\n"); }
}


/* v3.3: port of the Samsung stock sequence (phy-exynos-usb3p1.c: phy_exynos_usb_v3p1_enable, phy_version 0x301 =
 * main 0x300 / minor 1, not SS-capable path, common_block_disable=1, is_not_vbus_pad=1). PHY ctl block 0x10c00000:
 *   +04 LINK_CTRL  +20 CLKRST  +24 PWR  +50 UTMI  +54 HSP  +5c HSP_TEST.  PMU 0x15860000 + 0x72c bit0 = PHY isolation
 * (set = isolation released, from phy_isol(inst,0,mask): val=mask). Each step logs the registers touched. */
#define PHYB 0x10c00000
#define PMUB 0x15860000
static void phy_full(void)
{
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		volatile u32 *phy = fd < 0 ? 0 : k_mmap_rw(fd, PHYB);
		volatile u32 *pmu = fd < 0 ? 0 : k_mmap_rw(fd, PMUB);   /* page holding 0x72c */
		volatile u32 *dw = fd < 0 ? 0 : k_mmap_rw(fd, 0x10e0c000);
		if (!phy || !pmu || !dw) { out("mmap failed\n"); k_exit(2); }
#define SHOW(n) do { out(n); out(" ver="); hex(phy[0], 8); out(" LNK="); hex(phy[1], 8); out(" CLK="); hex(phy[0x20 / 4], 8); \
	out(" PWR="); hex(phy[0x24 / 4], 8); out(" UTMI="); hex(phy[0x50 / 4], 8); out(" HSP="); hex(phy[0x54 / 4], 8); \
	out(" TEST="); hex(phy[0x5c / 4], 8); out(" PMU72c="); hex(pmu[0x72c / 4], 8); out("\n"); } while (0)
		SHOW("start      ");
		if (!(pmu[0x72c / 4] & 1)) { pmu[0x72c / 4] |= 1; k_sleep(1); SHOW("iso off    "); }
		/* q-channel WA */
		phy[1] = (phy[1] | (1u << 11) | (1u << 10) | (1u << 9) | (1u << 12)) & ~(1u << 8);
		phy[1] |= 1u << 8;                                              SHOW("qch        ");
		/* PHY POR high (minor>=1): PHY20_SW_RST|PHY20_RST_SEL|PHY30_SW_RST|PHY30_RST_SEL */
		phy[0x20 / 4] |= (1u << 13) | (1u << 12) | (1u << 3) | (1u << 2);   SHOW("POR high   ");
		/* UTMI: clear FORCE_SUSPEND/SLEEP/DP,DM pulldown */
		phy[0x50 / 4] &= ~0xfu;
		/* HSP: common_block_disable -> EN_UTMISUSPEND | COMMONONN */
		phy[0x54 / 4] |= (1u << 9) | (1u << 8);                          SHOW("utmi/hsp   ");
		k_sleep(1);
		/* VBUS valid: bus filter bypass, FORCE_BVALID/VBUSVALID, HSP VBUSVLDEXT(SEL) */
		phy[1] |= 0xfu << 4;
		phy[0x50 / 4] |= 0x30;
		phy[0x54 / 4] |= 0x3000;                                        SHOW("vbus force ");
		/* phy_power_en: HS PHY SIDDQ off (main version 0x300) */
		phy[0x5c / 4] &= ~(1u << 24);                                   k_sleep(1); SHOW("SIDDQ off   ");
		/* POR low */
		phy[0x20 / 4] |= (1u << 12) | (1u << 2);
		phy[0x20 / 4] &= ~((1u << 13) | (1u << 3) | (1u << 1));
		k_sleep(1);                                                     SHOW("POR low    ");
		/* DWC3: run/stop toggle, then look at DSTS link state (4 = disconnected / waiting) */
		dw[0x704 / 4] &= ~0x80000000u; k_sleep(1);
		dw[0x704 / 4] |= 0x80000000u;  k_sleep(2);
		out("DCTL="); hex(dw[0x704 / 4], 8); out(" DSTS="); hex(dw[0x70c / 4], 8); out(" GUSB2PHYCFG="); hex(dw[0x200 / 4], 8); out("\n");
		show_file("/sys/class/udc/10e00000.usb/state", 1);
		out("check PC: lsusb / dmesg -w. Replug if nothing.\n");
		k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("  -> child killed by signal "); dec(st & 0x7f); out("\n"); }
}


/* v3.4: stop the bootloader-armed watchdogs the way the Samsung s3c2410_wdt driver does (exynos2100-v1/v2):
 *   WDT WTCON(+0): clear ENABLE(5) INTEN(2) RSTEN(0); WTCLRINT(+0xc)=1
 *   PMU NONCPU_OUT   cl0 0x1220 bit9, cl1 0x1720 bit7  -> cleared (counter disable)
 *   PMU NONCPU_INT_EN cl0 0x1244 bit2, cl1 0x1744 bit3 -> cleared (interrupt/reset mask)
 * Read-modify-write on those bits only; before/after values printed. RST_STAT = PMU+0x404 (bit24 cl0, bit25 cl1). */
static void wdt_stop(void)
{
	long pid = k_fork();
	if (pid == 0) {
		long fd = memopen(2 | 0x101000);
		volatile u32 *w0 = fd < 0 ? 0 : k_mmap_rw(fd, 0x10050000);
		volatile u32 *w1 = fd < 0 ? 0 : k_mmap_rw(fd, 0x10060000);
		volatile u32 *p0 = fd < 0 ? 0 : k_mmap_rw(fd, 0x15860000);
		volatile u32 *p1 = fd < 0 ? 0 : k_mmap_rw(fd, 0x15861000);
		if (!w0 || !w1 || !p0 || !p1) { out("wdt: mmap failed\n"); k_exit(2); }
#define WSHOW(n) do { out(n); out(" W0="); hex(w0[0], 8); out(" W1="); hex(w1[0], 8); out(" RST_STAT="); hex(p0[0x404 / 4], 8); \
	out(" OUT0="); hex(p1[0x220 / 4], 8); out(" INT0="); hex(p1[0x244 / 4], 8); out(" OUT1="); hex(p1[0x720 / 4], 8); \
	out(" INT1="); hex(p1[0x744 / 4], 8); out("\n"); } while (0)
		WSHOW("wdt before");
		w0[0] &= ~((1u << 5) | (1u << 2) | 1u);   w0[3] = 1;
		w1[0] &= ~((1u << 5) | (1u << 2) | 1u);   w1[3] = 1;
		p1[0x220 / 4] &= ~(1u << 9);  p1[0x244 / 4] &= ~(1u << 2);
		p1[0x720 / 4] &= ~(1u << 7);  p1[0x744 / 4] &= ~(1u << 3);
		WSHOW("wdt after ");
		out("WTCNT0="); hex(w0[2], 8); out(" WTCNT1="); hex(w1[2], 8); k_sleep(1); out(" later "); hex(w0[2], 8); out(" "); hex(w1[2], 8); out("\n");
		k_exit(0);
	}
	int st = 0; k_wait(pid, &st);
	if (st & 0x7f) { out("  -> wdt child killed by signal "); dec(st & 0x7f); out("\n"); }
}

static const struct reg blocks_a[] = {
	{ "DECON TRIG_CON/TE (expect 3061)", 0x19f00000, 0x030, 0x03c },
	{ "CHIPID",                          0x10000000, 0x000, 0x010 },
	{ "UART debug (USI)",                0x10540000, 0x000, 0x020 },
	{ "MCT",                             0x10040000, 0x000, 0x010 },
	{ "sysreg 0x11020000",               0x11020000, 0x000, 0x010 },
};
static const struct reg blocks_b[] = {
	{ "UFS HCI (CAP/VER)",               0x13100000, 0x000, 0x010 },
	{ "USB DWC3 GSNPSID (0xc120)",       0x10e0c000, 0x120, 0x124 },
	{ "USB PHY",                         0x10c00000, 0x000, 0x010 },
	{ "ACPM IPC",                        0x15900000, 0x000, 0x010 },
};

static void run(void)
{
	con = k_open(CONPATH);
	k_mount_proc();
	k_mount("sysfs", "/sys", "sysfs");
	k_mount("devtmpfs", "/d", "devtmpfs");
	memfd = k_openx(MEMPATH, 2 | 0x101000);   /* /d/ttyGS0 appears once g_serial binds */
	page("boot setup: USB PHY + watchdogs (once)");
	logfd = k_openc("/bootlog");
	/* v14: USB PHY is brought up by the kernel driver t2s_usbphy.c */
	wdt_stop();
	if (logfd >= 0) { k_close(logfd); logfd = -1; }
	if (k_fork() == 0) { monitor(); k_exit(0); }
	if (k_fork() == 0) { while (net_up() < 0) k_sleep(1); net_server(); k_exit(0); }
	if (k_fork() == 0) {   /* Arch rootfs receiver: busybox sh /rootfs.sh (log in /rootfs.log) */
		static char *a[] = { "busybox", "sh", "/rootfs.sh", 0 };
		k_execve("/bin/busybox", a, bb_env); k_exit(1);
	}
	hold();
	for (u64 cycle = 1;; cycle++) {
		page("S21+ initramfs init v5.0 (pid 1)");
		out("cycle "); dec(cycle); out("   pages hold "); dec(PAGE_SECS); out(" s each\n");
		show_file("/proc/version", 3);
		show_file("/proc/uptime", 1);
		show_file("/proc/meminfo", 6);
		hold();
		page("PHY regs (read-only)"); probe_regs(blocks_usb, sizeof blocks_usb / sizeof blocks_usb[0]); hold();
		page("CPUs (/proc/cpuinfo)"); show_file("/proc/cpuinfo", 120); hold();
		page("memory map (/proc/iomem)"); show_file("/proc/iomem", 130); hold();
		page("interrupts"); show_file("/proc/interrupts", 70); hold();
		page("kernel log (tail)"); dmesg_tail(130); hold();
		page("USB gadget"); show_file("/sys/class/udc/10e00000.usb/state", 1);
		probe_regs(blocks_usb, sizeof blocks_usb / sizeof blocks_usb[0]); hold();
		page("watchdogs, live counter check"); wdt_page(); hold();
		page("SoC blocks A (read-only)"); probe_regs(blocks_a, sizeof blocks_a / sizeof blocks_a[0]); hold();
		page("SoC blocks B (read-only)"); probe_regs(blocks_b, sizeof blocks_b / sizeof blocks_b[0]); hold();
#ifdef ONECYCLE
		break;
#endif
	}
}

#ifdef HOSTTEST
int main(void) { run(); return 0; }
#else
__attribute__((noreturn)) void _start(void) { run(); k_exit(0); for (;;) ; }
#endif
