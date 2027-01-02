// A kernel helper, called by its name: the kernel's monotonic clock is never zero after boot.
extern "C" unsigned long long bpf_ktime_get_ns(void);

extern "C" int helper_prog(void) { return bpf_ktime_get_ns() != 0 ? 1 : 0; }
