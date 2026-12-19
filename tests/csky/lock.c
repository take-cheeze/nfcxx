/* qemu's user mode cannot run mfcr and psrclr: the atomics' lock (lib/csky/atomic.c) for the tests */
__attribute__((weak)) unsigned nfcxx_atomic_lock(void) { return 0; }
__attribute__((weak)) void nfcxx_atomic_unlock(unsigned psr) { (void)psr; }
