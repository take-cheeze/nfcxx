extern int two(void);
int two(void) { return 2; }
int (*other(void))(void) { return two; }
