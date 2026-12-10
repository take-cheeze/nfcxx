/* a packed 12-byte struct with a u64 at offset 4 (libc's epoll_event in mrustc's C): class MEMORY in the psABI */
struct __attribute__((packed)) PkEv { unsigned events; unsigned long long data; };
struct PkEv pk_mk_gcc(unsigned e, unsigned long long d);
unsigned long long pk_sum_gcc(struct PkEv v);
