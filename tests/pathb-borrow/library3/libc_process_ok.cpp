// EXIT: 0
// Process-group, session and identity calls over scalars, with waitpid's status and the stdio character calls.
#include <cstdio>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
static int spawn_group() {
  pid_t c = fork();
  if (c == 0) {
    setsid();
    setpgid(0, 0);
    _exit(0);
  }
  int st = 0;
  pid_t r = waitpid(c, &st, 0);
  pid_t g = getpgid(c);
  return (int)r + (int)g + (int)getppid() + (int)getpgrp() + (int)(geteuid() + getgid() + getegid()) + (isatty(0) ? 1 : 0);
}
static int chars(std::FILE *f) {
  int c = std::fgetc(f);
  if (c != EOF) std::ungetc(c, f);
  c = std::getc(f);
  long at = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  std::rewind(f);
  int bad = std::feof(f) + std::ferror(f);
  std::clearerr(f);
  return c + (int)at + bad + fileno(f);
}
int main() { return spawn_group() + chars(stdin) > 1000 ? 1 : 0; }
