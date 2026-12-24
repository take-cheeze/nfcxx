/* nfcpoly's JSON parser and string quoting (lib/poly/nfcpoly_json.hpp) for a compiled program's JSON (json_prelude.rb,
 * mrbbc_json). A program that uses JSON links mrbrt_json.cpp, whose start registers it here; without it mrbbc_json raises
 * NotImplementedError. C99, and C++ for the implementation. */
#ifndef MRBRT_JSON_H
#define MRBRT_JSON_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { MRBBC_JSON_NULL, MRBBC_JSON_FALSE, MRBBC_JSON_TRUE, MRBBC_JSON_INT, MRBBC_JSON_NUM, MRBBC_JSON_STR, MRBBC_JSON_ARR, MRBBC_JSON_OBJ,
       MRBBC_JSON_BIG }; /* an Integer past 64 bits: its digits are str */
/* A node of a document, in document order: a container is followed by its n elements (a key and its value for an object's). */
typedef struct MrbbcJsonNode {
  int type;
  long long i;
  double d;
  const char *str;
  size_t len;
  unsigned long n;
} MrbbcJsonNode;
typedef struct MrbbcJsonHost {
  void *(*parse)(const char *text, size_t len, char *error, size_t error_size); /* a document, or NULL with the message in ERROR */
  void (*node)(const void *doc, unsigned long i, MrbbcJsonNode *out);
  void (*done)(void *doc);
  char *(*quote)(const char *text, size_t len, size_t *out_len); /* malloc'd */
} MrbbcJsonHost;
extern const MrbbcJsonHost *mrbbc_json_host;
#ifdef __cplusplus
}
#endif
#endif
