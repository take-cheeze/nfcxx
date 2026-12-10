/* Forced into QBE's parse.c (-include) when it is built for qbemir: parse.c's err() writes its message to stderr and
   calls exit(1); here the message goes to a memory stream and exit returns to qbemir_add_il (qbemir.c). QBE's source
   stays unchanged. */
#include <stdio.h>
#include <stdlib.h>
extern FILE *qbemir_parse_errf;
void qbemir_parse_exit(int) __attribute__((noreturn));
#undef stderr
#define stderr qbemir_parse_errf
#define exit qbemir_parse_exit
