#define _GNU_SOURCE 1
/* ptrace tracer: dump payloads of tzdev UIWSOCK SEND / RECV_MSG ioctls (all threads). */
#include <sys/ptrace.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/user.h>
#include <sys/uio.h>
#include <signal.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdint.h>
#include <elf.h>
#include <asm/ptrace.h>
#include <sys/uio.h>

static void readmem(pid_t pid, unsigned long addr, void *buf, size_t len)
{
	unsigned char *out = buf;
	size_t done = 0;
	while (done < len) {
		errno = 0;
		long v = ptrace(PTRACE_PEEKDATA, pid, (void *)(addr + done), 0);
		if (v == -1 && errno) break;
		size_t chunk = len - done < 8 ? len - done : 8;
		memcpy(out + done, &v, chunk);
		done += 8;
	}
	if (done < len) memset(out + done, 0, len - done);
}

static void dumphex(const unsigned char *p, size_t n)
{
	for (size_t i = 0; i < n && i < 80; i++)
		printf("%02x", p[i]);
	printf("\n");
	fflush(stdout);
}

struct sendarg { uint64_t buffer; uint64_t size; uint32_t flags; } __attribute__((packed));
struct msghdr_ {
	char *msgbuf; unsigned long msglen; char *msg_control;
	unsigned long msg_controllen; int32_t msg_flags;
};

struct slot { int used; int in; unsigned long fd, cmd, arg; };
static struct slot slots[1024];

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: iotrace prog [args...]\n"); return 1; }
	pid_t child = fork();
	if (child == 0) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		raise(SIGSTOP);
		execvp(argv[1], &argv[1]);
		perror("execvp");
		_exit(127);
	}
	int status;
	waitpid(child, &status, 0);
	ptrace(PTRACE_SETOPTIONS, child, 0,
	       PTRACE_O_TRACESYSGOOD | PTRACE_O_TRACEFORK | PTRACE_O_TRACEVFORK | PTRACE_O_TRACECLONE);
	ptrace(PTRACE_SYSCALL, child, 0, 0);
	unsigned char buf[8192];
	int nchild = 1;
	long iter = 0;

	while (nchild > 0) {
		pid_t pid = waitpid(-1, &status, __WALL);
		if (pid < 0) break;
		if (WIFEXITED(status) || WIFSIGNALED(status)) {
			if (--nchild <= 0) break;
			continue;
		}
		if (!WIFSTOPPED(status)) continue;
		int event = status >> 16;
		if (event == PTRACE_EVENT_CLONE || event == PTRACE_EVENT_FORK || event == PTRACE_EVENT_VFORK) {
			unsigned long newpid = 0;
			ptrace(PTRACE_GETEVENTMSG, pid, 0, &newpid);
			if (newpid) nchild++;
		}
		int sig = WSTOPSIG(status);
		if (sig == (SIGTRAP | 0x80)) {
			struct user_pt_regs regs;
			struct slot *sl = &slots[pid % 1024];
			struct iovec iov = { &regs, sizeof(regs) };
			if (ptrace(PTRACE_GETREGSET, pid, (void *)(uintptr_t)NT_PRSTATUS, &iov) == 0) {
				if (!sl->in) {
					sl->in = 1; sl->fd = regs.regs[0]; sl->cmd = regs.regs[1]; sl->arg = regs.regs[2];
					if (regs.regs[8] == 29) {
						if (regs.regs[1] == 0x40046384UL) {
							struct sendarg sa;
							readmem(pid, regs.regs[2], &sa, sizeof(sa));
							if (sa.size <= sizeof(buf)) {
								readmem(pid, sa.buffer, buf, sa.size);
								printf("[%d fd %lu SEND]", pid, regs.regs[0]);
								dumphex(buf, sa.size);
							}
						} else if (regs.regs[1] == 0x400c6378UL) {
							struct { uint64_t size; uint32_t write; } __attribute__((packed)) mr;
							readmem(pid, regs.regs[2], &mr, sizeof(mr));
							printf("[%d fd %lu MEMREG size=%llu write=%u]\n",
							       pid, regs.regs[0], (unsigned long long)mr.size, mr.write);
							fflush(stdout);
						} else if (regs.regs[1] == 0x40046382UL) {
							char nm[64] = {0};
							readmem(pid, regs.regs[2], nm, sizeof(nm)-1);
							printf("[%d fd %lu CONNECT %s]\n", pid, regs.regs[0], nm);
							fflush(stdout);
						}
					}
				} else {
					sl->in = 0;
					if (sl->cmd == 0xc0046385UL && (long)regs.regs[0] > 0) {
						struct msghdr_ m;
						readmem(pid, sl->arg, &m, sizeof(m));
						size_t n = (size_t)regs.regs[0];
						if (n <= sizeof(buf)) {
							readmem(pid, (unsigned long)m.msgbuf, buf, n);
							printf("[%d fd %lu RECV ret=%ld]", pid, sl->fd, (long)regs.regs[0]);
							dumphex(buf, n);
						}
					}
				}
			}
		}
		ptrace(PTRACE_SYSCALL, pid, 0, 0);
		if (++iter > 2000000) { kill(child, SIGKILL); break; }
	}
	return 0;
}
