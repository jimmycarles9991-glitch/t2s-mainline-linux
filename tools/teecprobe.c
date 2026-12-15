/* libteecl-mimic: InitializeContext (cxn A), then per-session cxn B:
 * PREPARE_SESSION + OPEN_SESSION (PUBLIC, no op) to FINGER trustlet. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define TZ_IOC_MAGIC 0x63
struct tz_uiwsock_connection { char name[256]; };
struct tz_uiwsock_data {
	uint64_t buffer; uint64_t size; uint32_t flags;
} __attribute__((__packed__));
struct tz_uiwsock_sockopt {
	int32_t level; int32_t optname; uint64_t optval; uint64_t optlen;
} __attribute__((__packed__));
struct tz_msghdr_ {
	char *msgbuf; unsigned long msglen; char *msg_control;
	unsigned long msg_controllen; int32_t msg_flags;
};
#define TZIO_UIWSOCK_CONNECT _IOW(TZ_IOC_MAGIC, 130, int)
#define TZIO_UIWSOCK_WAIT_CONNECTION _IOW(TZ_IOC_MAGIC, 131, int)
#define TZIO_UIWSOCK_SEND _IOW(TZ_IOC_MAGIC, 132, int)
#define TZIO_UIWSOCK_RECV_MSG _IOWR(TZ_IOC_MAGIC, 133, int)
#define TZIO_UIWSOCK_SETSOCKOPT _IOWR(TZ_IOC_MAGIC, 137, int)
struct tzio_mem_register { uint64_t size; uint32_t write; } __attribute__((__packed__));
#define TZIO_MEM_REGISTER _IOW(TZ_IOC_MAGIC, 120, struct tzio_mem_register)

struct cmd_request { uint32_t cmd; uint32_t serial; } __attribute__((packed));
struct cmd_reply { struct cmd_request base; uint32_t result; uint32_t origin; }
	__attribute__((packed));
struct cmd_reply_initialize_context { struct cmd_reply base; uint32_t ctx_id, group_id; }
	__attribute__((packed));
struct shared_buffer_description { uint32_t offset, size, id; } __attribute__((packed));
struct cmd_prepare_session {
	struct cmd_request base;
	uint8_t ta_uuid[16];
	uint32_t ctx_id;
	struct shared_buffer_description buf_desc;
} __attribute__((packed));
struct cmd_open_session {
	struct cmd_request base;
	uint32_t conn_meth;
	char conn_data[17];
	uint32_t fips_enabled;
	uint32_t op_param_types;
	uint8_t op_params[48];
	uint64_t cancel_time;
} __attribute__((packed));
struct cmd_reply_open_session {
	struct cmd_reply base;
	uint8_t session_id[16];
	uint32_t op_param_types;
	uint8_t op_params[48];
} __attribute__((packed));

static int open_cxn(const char *name)
{
	int fd = open("/dev/tziwsock", O_RDWR | O_CLOEXEC);
	if (fd < 0) { perror("open tziwsock"); exit(1); }
	uint32_t val = 256;
	struct tz_uiwsock_sockopt so = { .level = 0xfffd, .optname = 1,
		.optval = (uint64_t)(uintptr_t)&val, .optlen = 4 };
	if (ioctl(fd, TZIO_UIWSOCK_SETSOCKOPT, &so) < 0) { perror("setsockopt"); exit(1); }
	struct tz_uiwsock_connection conn = {0};
	strncpy(conn.name, name, sizeof(conn.name) - 1);
	if (ioctl(fd, TZIO_UIWSOCK_CONNECT, &conn) < 0) { perror("connect"); exit(1); }
	if (ioctl(fd, TZIO_UIWSOCK_WAIT_CONNECTION, 0) < 0) { perror("wait_connection"); exit(1); }
	printf("[%s] connected fd=%d\n", name, fd);
	return fd;
}

static long xchg(int fd, void *req, uint32_t rsize, void *rep, uint32_t repsize)
{
	struct tz_uiwsock_data data = {0};
	data.buffer = (uint64_t)(uintptr_t)req; data.size = rsize;
	if (ioctl(fd, TZIO_UIWSOCK_SEND, &data) < 0) { perror("send"); exit(1); }
	struct tz_msghdr_ m = {0};
	m.msgbuf = rep; m.msglen = repsize;
	long rc = ioctl(fd, TZIO_UIWSOCK_RECV_MSG, &m);
	if (rc < 0) { perror("recv"); exit(1); }
	return rc;
}

static void hex16(const uint8_t *p)
{
	for (int i = 0; i < 16; i++) printf("%02x", p[i]);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int tzfd = open("/dev/tzdev", O_RDWR | O_CLOEXEC);
	if (tzfd < 0) { perror("open tzdev"); return 1; }

	/* --- context connection --- */
	int a = open_cxn("root_task");
	struct cmd_request initreq = { .cmd = 1, .serial = 0 };
	struct cmd_reply_initialize_context initrep;
	memset(&initrep, 0, sizeof(initrep));
	long rc = xchg(a, &initreq, sizeof(initreq), &initrep, sizeof(initrep));
	printf("initctx rc=%ld cmd=%u serial=%u result=0x%x origin=%u ctx_id=%u group=%u\n",
	       rc, initrep.base.base.cmd, initrep.base.base.serial,
	       initrep.base.result, initrep.base.origin,
	       initrep.ctx_id, initrep.group_id);
	if (initrep.base.result != 0) return 2;

	/* --- upload FINGER TA image via iwshmem --- */
	char tapath[128];
	const char *uuidarg = argc > 1 ? argv[1] : "00000000-0000-0000-0000-46494e474502";
	snprintf(tapath, sizeof(tapath), "/vendor/tee/%s", uuidarg);
	FILE *tf = fopen(tapath, "rb");
	if (!tf) { perror("open TA file"); return 5; }
	fseek(tf, 0, SEEK_END); long tsize = ftell(tf); fseek(tf, 0, SEEK_SET);
	unsigned char *tbuf = malloc(tsize);
	if (fread(tbuf, 1, tsize, tf) != (size_t)tsize) { perror("read TA"); return 5; }
	fclose(tf);
	printf("TA %s size=%ld\n", tapath, tsize);
	int shfd = open("/dev/tziwshmem", O_RDWR | O_CLOEXEC);
	if (shfd < 0) { perror("open tziwshmem"); return 5; }
	int mode = argc > 2 ? atoi(argv[2]) : 0;
	struct tzio_mem_register mreg = { .size = (uint64_t)tsize, .write = (mode == 3) ? 1 : 0 };
	long shid = ioctl(shfd, TZIO_MEM_REGISTER, &mreg);
	if (shid < 0) { perror("MEM_REGISTER"); return 5; }
	printf("iwshmem id=%ld fd=%d\n", shid, shfd);
	long rounded = (tsize + 4095) & ~4095L;
	void *region = mmap(NULL, rounded, PROT_READ|PROT_WRITE, MAP_SHARED, shfd, 0);
	if (region == MAP_FAILED) { perror("mmap region"); return 5; }
	if (mode == 7) { /* ELF only: skip 8B SEC2 hdr; size = tsize-8 (incl PKCS7 trailer) */
		memcpy(region, tbuf + 8, tsize - 8);
		tsize -= 8;
	} else if (mode == 8) { /* strip SEC2 hdr + PKCS7 trailer (1263B for FINGER) */
		long elflen = tsize - 8 - 1263;
		memcpy(region, tbuf + 8, elflen);
		tsize = elflen;
	} else {
		memcpy(region, tbuf, tsize);
	}
	printf("copied TA into region %p memcmp=%d first8=%02x%02x%02x%02x tail=%02x%02x\n", region,
	       memcmp(region, tbuf, tsize),
	       ((unsigned char*)region)[0], ((unsigned char*)region)[1],
	       ((unsigned char*)region)[2], ((unsigned char*)region)[3],
	       ((unsigned char*)region)[tsize-2], ((unsigned char*)region)[tsize-1]);
	/* SET_SHMEM_RIGHTS on ctx cxn (serial 1) */
	int ctxserial = 1;
	if (mode == 6) {
		int c = open_cxn("root_task");
		struct cmd_request otdc = { .cmd = 10, .serial = 0 };
		struct cmd_reply otdcrep; memset(&otdcrep, 0, sizeof(otdcrep));
		rc = xchg(c, &otdc, sizeof(otdc), &otdcrep, sizeof(otdcrep));
		printf("fresh open_tzdaemon_conn rc=%ld cmd=%u result=0x%x origin=%u\n", rc,
		       otdcrep.base.cmd, otdcrep.result, otdcrep.origin);
		close(c);
	}
	if (mode == 5) {
		struct cmd_request otdc = { .cmd = 10, .serial = 1 };
		struct cmd_reply otdcrep; memset(&otdcrep, 0, sizeof(otdcrep));
		rc = xchg(a, &otdc, sizeof(otdc), &otdcrep, sizeof(otdcrep));
		printf("open_tzdaemon_conn rc=%ld cmd=%u result=0x%x origin=%u\n", rc,
		       otdcrep.base.cmd, otdcrep.result, otdcrep.origin);
		ctxserial = 2;
	}
	struct { struct cmd_request base; struct shared_buffer_description d; } rights;
	memset(&rights, 0, sizeof(rights));
	rights.base.cmd = 3; rights.base.serial = ctxserial;
	rights.d.offset = 0; rights.d.size = (uint32_t)((mode == 2) ? rounded : tsize); rights.d.id = (uint32_t)shid;
	struct cmd_reply rightrep; memset(&rightrep, 0, sizeof(rightrep));
	rc = xchg(a, &rights, sizeof(rights), &rightrep, sizeof(rightrep));
	printf("setrights rc=%ld cmd=%u result=0x%x origin=%u\n", rc,
	       rightrep.base.cmd, rightrep.result, rightrep.origin);
	if (rightrep.result != 0) { printf("SET_RIGHTS FAILED\n"); return 6; }

	/* --- session connection --- */
	int b = open_cxn("root_task");
	struct cmd_prepare_session prep;
	memset(&prep, 0, sizeof(prep));
	prep.base.cmd = 4; /* PREPARE_SESSION */
	prep.base.serial = argc > 3 ? (uint32_t)atoi(argv[3]) : 0;
	uint8_t finger[16] = {0};
	{ /* proper TEEC_UUID string parse: fields BE in text, LE on wire */
	  unsigned tlow = 0, tmid = 0, thi = 0;
	  unsigned clk[2] = {0, 0};
	  unsigned node[6] = {0};
	  sscanf(uuidarg, "%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
		 &tlow, &tmid, &thi, &clk[0], &clk[1],
		 &node[0], &node[1], &node[2], &node[3], &node[4], &node[5]);
	  uint32_t lo = tlow; uint16_t mi = tmid, hi = thi;
	  memcpy(finger, &lo, 4); memcpy(finger + 4, &mi, 2); memcpy(finger + 6, &hi, 2);
	  finger[8] = clk[0]; finger[9] = clk[1];
	  for (int i = 0; i < 6; i++) finger[10 + i] = node[i];
	}
	memcpy(prep.ta_uuid, finger, 16);
	prep.ctx_id = initrep.ctx_id;
	if (mode == 4) {
		prep.buf_desc.offset = 0; prep.buf_desc.size = 0; prep.buf_desc.id = 0;
	} else {
		prep.buf_desc.offset = 0;
		prep.buf_desc.size = (uint32_t)((mode == 1 || mode == 2) ? rounded : tsize);
		prep.buf_desc.id = (uint32_t)shid;
	}
	struct cmd_reply preprep;
	memset(&preprep, 0, sizeof(preprep));
	rc = xchg((argc > 4 && atoi(argv[4]) == 1) ? a : b, &prep, sizeof(prep), &preprep, sizeof(preprep));
	printf("prepare rc=%ld cmd=%u serial=%u result=0x%x origin=%u\n",
	       rc, preprep.base.cmd, preprep.base.serial, preprep.result, preprep.origin);
	if (preprep.result != 0) { printf("PREPARE FAILED\n"); return 3; }

	struct cmd_open_session open;
	memset(&open, 0, sizeof(open));
	open.base.cmd = 5; /* OPEN_SESSION */
	open.base.serial = prep.base.serial + 1;
	open.conn_meth = 0; /* LOGIN_PUBLIC */
	open.fips_enabled = 0;
	open.op_param_types = 0;
	open.cancel_time = UINT64_MAX;
	struct cmd_reply_open_session openrep;
	memset(&openrep, 0, sizeof(openrep));
	rc = xchg(b, &open, sizeof(open), &openrep, sizeof(openrep));
	printf("open rc=%ld cmd=%u serial=%u result=0x%x origin=%u op_types=0x%x session_id=",
	       rc, openrep.base.base.cmd, openrep.base.base.serial,
	       openrep.base.result, openrep.base.origin, openrep.op_param_types);
	hex16(openrep.session_id);
	printf("\n");
	if (openrep.base.result != 0) { printf("OPEN FAILED\n"); return 4; }
	printf("FINGER SESSION OPEN OK\n");
	close(b);
	close(a);
	close(tzfd);
	return 0;
}
