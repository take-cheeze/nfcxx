// EXIT: 0
// Path calls, descriptors, getcwd into a zeroed buffer, setenv and pipe.
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
int main() {
  char cwd[256] = {0};
  if (!getcwd(cwd, sizeof cwd)) return 1;
  mkdir("/tmp/nfcxx_a", 0755);
  rename("/tmp/nfcxx_a", "/tmp/nfcxx_b");
  rmdir("/tmp/nfcxx_b");
  if (chdir(cwd) != 0) return 2;
  setenv("NFCXX_X", "1", 1);
  int fds[2];
  if (pipe(fds) != 0) return 3;
  int d = dup(fds[0]);
  lseek(d, 0, SEEK_SET);
  close(d);
  close(fds[0]);
  close(fds[1]);
  pid_t p = fork();
  if (p == 0) _exit(0);
  return getpid() > 0 ? 0 : 4;
}
