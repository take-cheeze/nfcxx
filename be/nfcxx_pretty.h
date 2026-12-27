/* __PRETTY_FUNCTION__ in GCC's words. Libraries read enumerator and type names out of the text (magic_enum, nameof), and take GCC's form for
   granted when __GNUC__ is defined: `const char* f() [with E = Color; E ...V = {Color::red, (Color)7}; N = long unsigned int]`.
   nfcxx_gcc_text (il_to_str.c) is on while get_pretty_function_name (expr.c) writes: the names of the integer types are GCC's, and a
   constant has no suffix and a function type no noexcept. */
#ifndef NFCXX_PRETTY_H
#define NFCXX_PRETTY_H
#include <string.h>
#include <ctype.h>

extern "C" int nfcxx_gcc_text; /* (one variable, whichever namespace declares it) */

/* s starts at the `(` of a declarator, `(*)(char)` or `(&)[3]`, and not of a parameter list */
static inline int nfcxx_gcc_declarator(const char *s)
{
  int depth = 0;
  for (; *s != '\0'; s++) {
    if (*s == '(') depth++;
    else if (*s == ')' && --depth == 0) return s[1] == '(' || s[1] == '[';
  }
  return 0;
}

/* `const char *f(T &)` as GCC writes it: `const char* f(T&)`. The text gets no longer. */
static inline void nfcxx_gcc_pointers(char *s)
{
  char *to = s;
  const char *from = s;
  while (*from != '\0') {
    char before = to == s ? '\0' : to[-1];
    if (*from == ' ' && (from[1] == '*' || from[1] == '&') && (isalnum((unsigned char)before) || strchr("_>*&", before) != NULL) && before != '\0') {
      int is_operator = to - s >= 8 && memcmp(to - 8, "operator", 8) == 0;
      from++;
      while (*from == '*' || *from == '&') *to++ = *from++;
      if (!is_operator && (isalpha((unsigned char)*from) || (*from != '\0' && (strchr("_.<:", *from) != NULL || (*from == '(' && nfcxx_gcc_declarator(from)))))) *to++ = ' ';
    } else {
      *to++ = *from++;
    }
  }
  *to = '\0';
}

/* The name of an integer type (spelled as the C++ standard's text has it) in GCC's words. */
static inline const char *nfcxx_gcc_int_name(const char *name)
{
  static const char *const names[][2] = {
    { "short", "short int" }, { "unsigned short", "short unsigned int" }, { "long", "long int" }, { "unsigned long", "long unsigned int" },
    { "long long", "long long int" }, { "unsigned long long", "long long unsigned int" },
    { "__int128_t", "__int128" }, { "__uint128_t", "__int128 unsigned" } };
  for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
    if (strcmp(name, names[i][0]) == 0) return names[i][1];
  }
  return name;
}
#endif
