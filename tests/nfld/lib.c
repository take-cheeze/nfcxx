/* one object of the archive for each -DPART */
#if PART == 1
int from_archive(void) { return 1; }
int weakly_wanted(void) { return 99; } /* (in the member that from_archive brings) */
#elif PART == 2
int only_weak(void) { return 5; } /* (nothing but a weak reference asks for it: not read) */
#elif PART == 3
int never(void) { return missing_everywhere(); }
#endif
