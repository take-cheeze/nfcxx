/* The program's presym table: nfcx_presym.h, written by the program's generator over its native sources (the MRB_SYM,
 * MRB_IVSYM, ... names they use) and found on the include path. Every unit of one program must see the same table, as the
 * names are one inline variable. Without one, no name is a presym: every symbol is interned at run time, and an MRB_SYM use
 * does not compile. */
#ifndef NFCX_PRESYM_TABLE_H
#define NFCX_PRESYM_TABLE_H
#if __has_include("nfcx_presym.h")
#include "nfcx_presym.h"
#else
#define NFCX_PRESYM_COUNT 0
#ifdef __cplusplus
inline const char *const nfcx_presym_names[NFCX_PRESYM_COUNT + 1] = {NULL};
#else
static const char *const nfcx_presym_names[NFCX_PRESYM_COUNT + 1] = {NULL};
#endif
#define MRB_SYM(n) MRB_SYM__##n
#define MRB_SYM_B(n) MRB_SYM_B__##n
#define MRB_SYM_Q(n) MRB_SYM_Q__##n
#define MRB_SYM_E(n) MRB_SYM_E__##n
#define MRB_IVSYM(n) MRB_IVSYM__##n
#define MRB_GVSYM(n) MRB_GVSYM__##n
#define MRB_CVSYM(n) MRB_CVSYM__##n
#define MRB_OPSYM(n) MRB_OPSYM__##n
#endif
#endif
