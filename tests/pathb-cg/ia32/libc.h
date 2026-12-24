// What the tests' C needs of a C library, for a host without a 32-bit one (rt.c has it). <stdio.h>, <string.h> and <math.h> here include it.
#pragma once
typedef __SIZE_TYPE__ size_t;
extern void *stdout;
int printf(const char *, ...), puts(const char *), fflush(void *);
void *memset(void *, int, size_t), *memcpy(void *, const void *, size_t);
#define isnan(x) __builtin_isnan(x)
