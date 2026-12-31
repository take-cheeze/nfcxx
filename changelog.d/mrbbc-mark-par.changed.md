mrbbc: the conservative collector marks a heap of 32 MB or more of live objects on helper threads as well (MARK_PAR): one per
processor beyond the first, two at most; `MRBBC_GC_THREADS=n` sets the number at any size of heap (`0` turns it off) and
`-DMRBBC_NO_GC_THREADS` builds without it. The walk of a collection of the pinned Discourse world (one million objects)
went from about 74 ms to about 29 ms. The buffers of the dead objects a sweep finds are
freed by a helper while the program runs on (the sweep went from about 38 ms to about 27 ms).
