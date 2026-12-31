// EXIT: 1
// DIAG: use-after-scope: name
// The contracts hide no lifetime of the program's own: a copy of an entry's name in a local that ended is still reported.
#include <dirent.h>
int main() {
  DIR *d = opendir("/");
  if (!d) return 0;
  const char *p = nullptr;
  if (struct dirent *e = readdir(d)) { char name[2] = {e->d_name[0], 0}; p = name; }
  closedir(d);
  return p ? *p : 0;
}
