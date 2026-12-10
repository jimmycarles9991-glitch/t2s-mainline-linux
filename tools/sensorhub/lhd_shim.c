/* Force syscall-based time functions: bionic vdso parser misreads
 * mainline kernel vdso_data on this kernel -> busy-wait spins. */
struct timespec { long tv_sec; long tv_nsec; };
struct timeval { long tv_sec; long tv_usec; };
static long sys3(long n, long a, long b, long c)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}
int clock_gettime(int clk, struct timespec *tp) { return (int)sys3(113, clk, (long)tp, 0); }
int __clock_gettime64(int clk, struct timespec *tp) { return (int)sys3(113, clk, (long)tp, 0); }
int gettimeofday(struct timeval *tv, void *tz) { return (int)sys3(169, (long)tv, (long)tz, 0); }
long time(long *t) { struct timespec ts; sys3(113, 0, (long)&ts, 0); if (t) *t = ts.tv_sec; return ts.tv_sec; }
int timespec_get(struct timespec *tp, int type) { (void)type; return sys3(113, 0, (long)tp, 0) == 0; }

/* Binder property waits: no servicemanager/property area on ALARM.
 * Report "absent" immediately instead of spinning forever. */
static int t2s_wait_for_property(void *a, void *b, long long c)
    __asm__("_ZN7android4base15WaitForPropertyERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEES9_NS1_6chrono8durationIxNS1_5ratioILl1ELl1000EEEEE");
static int t2s_wait_for_property(void *a, void *b, long long c)
{ (void)a; (void)b; (void)c; return 0; }

static int t2s_wait_for_property_creation(void *a, long long c)
    __asm__("_ZN7android4base23WaitForPropertyCreationERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEENS1_6chrono8durationIxNS1_5ratioILl1ELl1000EEEEE");
static int t2s_wait_for_property_creation(void *a, long long c)
{ (void)a; (void)c; return 0; }

int AServiceManager_isDeclared(const char *name) { (void)name; return 0; }
