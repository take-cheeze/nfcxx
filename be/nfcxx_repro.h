/* Reproducible output (docs/notes/reproducible.md): the date of __DATE__ and __TIME__, and the file names that end in the
   program (__FILE__, __BASE_FILE__, __builtin_FILE, std::source_location) or in its debug information.
   Included by the front end files that scripts/edg-repro.rb patches, for both front ends (scripts/setup-pathb.sh and
   scripts/setup-edg.sh), and by be/nfcxx_ir.c.

   SOURCE_DATE_EPOCH   seconds since 1970: the date, in UTC, instead of the clock's (as gcc)
   NFCXX_FILE_SPELLING lines "REAL<TAB>GIVEN": the name REAL (a file, or a directory when it ends in '/') as the command line
                       gave it. The driver passes real paths to the front end, and gcc has the names as they were given.
   NFCXX_PREFIX_MAP    lines "-ffile-prefix-map=OLD=NEW", "-fmacro-prefix-map=OLD=NEW" and "-fdebug-prefix-map=OLD=NEW": the
                       options as given. As with gcc, the last one that matches is used and OLD ends at the last '='. */
#ifndef NFCXX_REPRO_H
#define NFCXX_REPRO_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The time as ctime gives it, "Sun Sep 16 01:03:52 1973\n" */
static inline char *nfcxx_date_time(const time_t *now)
{
  const char *text = getenv("SOURCE_DATE_EPOCH");
  char *end = NULL;
  long long epoch;
  time_t when;
  struct tm *utc;
  if (text == NULL || *text == 0) return ctime(now);
  errno = 0;
  epoch = strtoll(text, &end, 10);
  if (text[0] < '0' || text[0] > '9' || *end != 0 || errno != 0 || epoch > 253402300799LL) {
    fprintf(stderr, "error: environment variable SOURCE_DATE_EPOCH must expand to a non-negative integer less than or "
                    "equal to 253402300799\n");
    exit(4);
  }
  when = (time_t)epoch;
  utc = gmtime(&when);
  return utc == NULL ? NULL : asctime(utc);
}

/* HEAD (N bytes) and TAIL as one string, never freed: the callers keep the name for the whole run */
static inline const char *nfcxx_name_join(const char *head, size_t n, const char *tail)
{
  char *name = (char *)malloc(n + strlen(tail) + 1);
  if (name == NULL) return tail;
  memcpy(name, head, n);
  strcpy(name + n, tail);
  return name;
}

/* NAME through the prefix maps of KIND ("macro" or "debug"), or NAME */
static inline const char *nfcxx_map_name(const char *name, const char *kind)
{
  const char *line = getenv("NFCXX_PREFIX_MAP");
  const char *best = NULL, *best_end = NULL;
  size_t best_old = 0;
  while (line != NULL && *line != 0) {
    const char *end = strchr(line, '\n');
    const char *p, *eq;
    if (end == NULL) end = line + strlen(line);
    if (strncmp(line, "-ffile-prefix-map=", 18) == 0) p = line + 18;
    else if (strncmp(line, "-f", 2) == 0 && strncmp(line + 2, kind, 5) == 0 && strncmp(line + 7, "-prefix-map=", 12) == 0) p = line + 19;
    else p = NULL;
    for (eq = end; p != NULL && eq > p && *eq != '='; eq--) ;
    if (p != NULL && *eq == '=' && strncmp(name, p, (size_t)(eq - p)) == 0) {
      best = eq + 1;
      best_end = end;
      best_old = (size_t)(eq - p);
    }
    line = *end == 0 ? end : end + 1;
  }
  return best == NULL ? name : nfcxx_name_join(best, (size_t)(best_end - best), name + best_old);
}

/* NAME as the command line gave it, or NAME: the longest REAL that matches, the first of two alike */
static inline const char *nfcxx_given_name(const char *name)
{
  const char *line = getenv("NFCXX_FILE_SPELLING");
  const char *best = NULL, *best_end = NULL;
  size_t best_old = 0;
  while (line != NULL && *line != 0) {
    const char *end = strchr(line, '\n');
    const char *tab;
    if (end == NULL) end = line + strlen(line);
    tab = (const char *)memchr(line, '\t', (size_t)(end - line));
    if (tab != NULL && tab > line) {
      size_t n = (size_t)(tab - line);
      if (n > best_old && strncmp(name, line, n) == 0 && (tab[-1] == '/' || name[n] == 0)) {
        best = tab + 1;
        best_end = end;
        best_old = n;
      }
    }
    line = *end == 0 ? end : end + 1;
  }
  return best == NULL ? name : nfcxx_name_join(best, (size_t)(best_end - best), name + best_old);
}

/* The name of __FILE__ and its kin. PHYSICAL: the name of the file itself; a name that a #line gave is not respelled. */
static inline const char *nfcxx_macro_name(const char *name, const char *physical)
{
  if (name == NULL) return name;
  if (physical != NULL && strcmp(name, physical) == 0) name = nfcxx_given_name(name);
  return nfcxx_map_name(name, "macro");
}

#endif /* NFCXX_REPRO_H */
