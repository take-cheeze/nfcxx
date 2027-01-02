// A kernel helper returning a u32: the CPU the program runs on is below 4096 on any machine this suite runs on.
extern "C" unsigned int bpf_get_smp_processor_id(void);

extern "C" int helper_prog(void) { return bpf_get_smp_processor_id() < 4096u ? 1 : 0; }
