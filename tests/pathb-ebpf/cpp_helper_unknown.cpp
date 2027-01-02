// Not a helper the subset knows: the emitter refuses the call.
extern "C" int bpf_not_a_helper(void);

extern "C" int helper_prog(void) { return bpf_not_a_helper(); }
