/* The runtime's host layer (mrbrt_uv.h) on plain POSIX calls, for a host without libuv: Emscripten's (the wasm builds of
 * scripts/setup-mrbbc-wasm.rb, docs/notes/mrbbc-pathb.md, "WebAssembly"). Link it in place of mrbrt_uv.c, with the runtime
 * compiled with MRBBC_LIBUV=1. The file system, the working directory and the environment are the host's; child processes
 * are not: every spawn fails with ENOSYS. Error codes are negative errno values, as libuv's are on a POSIX host. C99. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1 /* flock, SIGWINCH: what POSIX has not */
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1 /* flock(2), DT_ constants */
#endif
#include "mrbrt_uv.h"
/* A host without child processes, poll or signals: Emscripten's, and the PSP's newlib (rpg-maker-clone's player). */
#if defined(__EMSCRIPTEN__) || defined(__PSP__)
#define MRBBC_POSIX_NO_CHILD 1
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#ifndef MRBBC_POSIX_NO_CHILD
#include <poll.h>
#endif
#include <signal.h>
#include <stdio.h> /* rename */
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/time.h>
#ifndef MRBBC_POSIX_NO_CHILD
#include <sys/wait.h>
#endif
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif

extern char **environ;

#define FAIL() (-errno)

int mrbbc_uv_open(const char *path, int writing) {
  int fd = open(path, writing ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY, 0666);
  return fd < 0 ? FAIL() : fd;
}

int mrbbc_uv_open_at(const char *path, long long offset) {
  int fd = open(path, O_WRONLY | O_CREAT, 0666);
  if (fd >= 0 && lseek(fd, (off_t)offset, SEEK_SET) < 0) {
    int e = FAIL();
    close(fd);
    return e;
  }
  return fd < 0 ? FAIL() : fd;
}

int mrbbc_uv_close(int fd) { return close(fd) == 0 ? 0 : FAIL(); }

long mrbbc_uv_read(int fd, char *data, unsigned int size) {
  ssize_t n;
  do n = read(fd, data, size);
  while (n < 0 && errno == EINTR);
  return n < 0 ? FAIL() : (long)n;
}

long mrbbc_uv_write(int fd, const char *data, unsigned int size) {
  size_t done = 0;
  while (done < size) {
    ssize_t n = write(fd, data + done, size - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return FAIL();
    }
    done += (size_t)n;
  }
  return (long)done;
}

int mrbbc_uv_test(const char *path, const char *method) {
  struct stat st;
  if (strcmp(method, "executable?") == 0) return access(path, X_OK) == 0;
  if (strcmp(method, "readable?") == 0) return access(path, R_OK) == 0;
  if (strcmp(method, "writable?") == 0) return access(path, W_OK) == 0;
  if (stat(path, &st) != 0) return 0;
  if (strcmp(method, "file?") == 0) return S_ISREG(st.st_mode) ? 1 : 0;
  if (strcmp(method, "directory?") == 0) return S_ISDIR(st.st_mode) ? 1 : 0;
  return 1;
}

int mrbbc_uv_open_flags(const char *path, int flags, int perm) {
  int fd = open(path, flags | O_CLOEXEC, perm); /* as libuv opens */
  return fd < 0 ? FAIL() : fd;
}

int mrbbc_uv_mode_flags(char kind, int plus) {
  int rw = plus ? O_RDWR : kind == 'r' ? O_RDONLY : O_WRONLY;
  if (kind == 'r') return rw;
  if (kind == 'w') return rw | O_CREAT | O_TRUNC;
  if (kind == 'a') return rw | O_CREAT | O_APPEND;
  return -1;
}

int mrbbc_uv_flags_access(int flags) {
  int acc = flags & O_ACCMODE;
  return acc == O_RDONLY ? 1 : acc == O_WRONLY ? 2 : 3;
}

int mrbbc_uv_file_const(const char *name, long *value) {
  static const struct { const char *name; long value; } consts[] = {
      {"RDONLY", O_RDONLY}, {"WRONLY", O_WRONLY}, {"RDWR", O_RDWR}, {"CREAT", O_CREAT}, {"EXCL", O_EXCL},
      {"TRUNC", O_TRUNC}, {"APPEND", O_APPEND}, {"NONBLOCK", O_NONBLOCK},
      {"LOCK_SH", LOCK_SH}, {"LOCK_EX", LOCK_EX}, {"LOCK_NB", LOCK_NB}, {"LOCK_UN", LOCK_UN},
  };
  size_t i;
  for (i = 0; i < sizeof consts / sizeof consts[0]; i++) {
    if (strcmp(consts[i].name, name) == 0) {
      *value = consts[i].value;
      return 1;
    }
  }
  return 0;
}

static int kind_of(mode_t mode) {
  return S_ISREG(mode) ? MRBBC_UV_FILE : S_ISDIR(mode) ? MRBBC_UV_DIR : S_ISLNK(mode) ? MRBBC_UV_LINK : MRBBC_UV_OTHER;
}

int mrbbc_uv_stat(const char *path, int follow, long long *size, int *kind) {
  struct stat st;
  if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) return FAIL();
  *size = (long long)st.st_size;
  *kind = kind_of(st.st_mode);
  return 0;
}

int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6], long long meta[6]) {
  struct stat st;
  if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) return FAIL();
  *size = (long long)st.st_size;
  *kind = kind_of(st.st_mode);
#ifdef __PSP__
  /* newlib's struct stat has whole-second times only */
  times[0] = (long long)st.st_atime;
  times[1] = 0;
  times[2] = (long long)st.st_mtime;
  times[3] = 0;
  times[4] = (long long)st.st_ctime;
  times[5] = 0;
#else
  times[0] = (long long)st.st_atim.tv_sec;
  times[1] = (long long)st.st_atim.tv_nsec;
  times[2] = (long long)st.st_mtim.tv_sec;
  times[3] = (long long)st.st_mtim.tv_nsec;
  times[4] = (long long)st.st_ctim.tv_sec;
  times[5] = (long long)st.st_ctim.tv_nsec;
#endif
  if (meta != NULL) {
    meta[0] = (long long)st.st_dev;
    meta[1] = (long long)st.st_ino;
    meta[2] = (long long)st.st_nlink;
    meta[3] = (long long)st.st_uid;
    meta[4] = (long long)st.st_gid;
    meta[5] = (long long)st.st_mode;
  }
  return 0;
}

static int set_times(const char *path, double atime, double mtime) {
  struct timespec ts[2];
  ts[0].tv_sec = (time_t)atime;
  ts[0].tv_nsec = (long)((atime - (double)ts[0].tv_sec) * 1e9);
  ts[1].tv_sec = (time_t)mtime;
  ts[1].tv_nsec = (long)((mtime - (double)ts[1].tv_sec) * 1e9);
  return utimensat(AT_FDCWD, path, ts, 0) == 0 ? 0 : FAIL();
}

int mrbbc_uv_utime(const char *path, double atime, double mtime) { return set_times(path, atime, mtime); }
int mrbbc_uv_unlink(const char *path) { return unlink(path) == 0 ? 0 : FAIL(); }
int mrbbc_uv_rmdir(const char *path) { return rmdir(path) == 0 ? 0 : FAIL(); }
int mrbbc_uv_mkdir(const char *path, int mode) { return mkdir(path, (mode_t)mode) == 0 ? 0 : FAIL(); }
int mrbbc_uv_rename(const char *from, const char *to) { return rename(from, to) == 0 ? 0 : FAIL(); }
int mrbbc_uv_chmod(const char *path, int mode) { return chmod(path, (mode_t)mode) == 0 ? 0 : FAIL(); }
int mrbbc_uv_fchmod(int fd, int mode) { return fchmod(fd, (mode_t)mode) == 0 ? 0 : FAIL(); }
int mrbbc_uv_fsync(int fd) { return fsync(fd) == 0 ? 0 : FAIL(); }

int mrbbc_uv_realpath(const char *path, char **out) {
  *out = realpath(path, NULL);
  return *out == NULL ? FAIL() : 0;
}

int mrbbc_uv_copyfile(const char *from, const char *to) {
  char buf[65536];
  int in = open(from, O_RDONLY), out, err = 0;
  struct stat st;
  if (in < 0) return FAIL();
  if (fstat(in, &st) != 0) {
    err = FAIL();
    close(in);
    return err;
  }
  out = open(to, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
  if (out < 0) {
    err = FAIL();
    close(in);
    return err;
  }
  for (;;) {
    long n = mrbbc_uv_read(in, buf, sizeof buf);
    if (n <= 0) {
      if (n < 0) err = (int)n;
      break;
    }
    n = mrbbc_uv_write(out, buf, (unsigned int)n);
    if (n < 0) {
      err = (int)n;
      break;
    }
  }
  close(in);
  if (close(out) != 0 && err == 0) err = FAIL();
  return err;
}

int mrbbc_uv_touch_now(const char *path) { return utimensat(AT_FDCWD, path, NULL, 0) == 0 ? 0 : FAIL(); }

int mrbbc_uv_flock(int fd, int op) {
  if (flock(fd, op) == 0) return 0;
  if (errno == EWOULDBLOCK) return 1;
  return FAIL();
}

int mrbbc_uv_cwd(char *buf, size_t size) { return getcwd(buf, size) != NULL ? 0 : FAIL(); }

long mrbbc_uv_scandir(const char *path, char **names, int **kinds) {
  DIR *d = opendir(path);
  struct dirent *ent;
  size_t used = 0, cap = 64;
  long count = 0, cap_k = 8;
  char *buf;
  int *k;
  if (d == NULL) return FAIL();
  buf = malloc(cap);
  k = malloc((size_t)cap_k * sizeof *k);
  if (buf == NULL || k == NULL) goto nomem;
  while ((ent = readdir(d)) != NULL) {
    size_t len = strlen(ent->d_name) + 1;
    if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
    if (used + len > cap) {
      char *grown;
      while (used + len > cap) cap *= 2;
      grown = realloc(buf, cap);
      if (grown == NULL) goto nomem;
      buf = grown;
    }
    if (count == cap_k) {
      int *grown = realloc(k, (size_t)(cap_k *= 2) * sizeof *k);
      if (grown == NULL) goto nomem;
      k = grown;
    }
    memcpy(buf + used, ent->d_name, len);
    used += len;
#ifdef DT_UNKNOWN
    k[count++] = ent->d_type == DT_REG ? MRBBC_UV_FILE : ent->d_type == DT_DIR ? MRBBC_UV_DIR :
                 ent->d_type == DT_LNK ? MRBBC_UV_LINK : ent->d_type == DT_UNKNOWN ? MRBBC_UV_UNKNOWN : MRBBC_UV_OTHER;
#else
    k[count++] = MRBBC_UV_UNKNOWN;
#endif
  }
  closedir(d);
  *names = buf;
  *kinds = k;
  return count;
nomem:
  free(buf);
  free(k);
  closedir(d);
  return -ENOMEM;
}

int mrbbc_uv_fnmatch(const char *pattern, const char *name) { return fnmatch(pattern, name, FNM_PERIOD) == 0; }

/* ---- child processes ---- */
#ifdef MRBBC_POSIX_NO_CHILD
int mrbbc_uv_child_run(const MrbbcUvChildOpts *opts, MrbbcUvCapture *cap, int *pid, int *status) {
  (void)opts; (void)pid; (void)status;
  cap->out = cap->err = NULL;
  cap->out_len = cap->err_len = 0;
  return -ENOSYS;
}

int mrbbc_uv_child_spawn(const MrbbcUvChildOpts *opts, int *pid) {
  (void)opts; (void)pid;
  return -ENOSYS;
}

int mrbbc_uv_child_wait(int pid, int nohang, int *done_pid, int *status) {
  (void)pid; (void)nohang; (void)done_pid; (void)status;
  return 1; /* ECHILD: no child was spawned */
}
#else
static int posix_wait_status(int ws) {
  return WIFSIGNALED(ws) ? (WTERMSIG(ws) & 0x7f) : (WIFEXITED(ws) ? ((WEXITSTATUS(ws) & 0xff) << 8) : ws);
}

static int posix_set_cloexec(int fd) {
  int fl = fcntl(fd, F_GETFD);
  return fl < 0 ? -1 : fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

static int posix_set_nonblock(int fd) {
  int fl = fcntl(fd, F_GETFL);
  return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static void posix_close_pair(int p[2]) {
  if (p[0] >= 0) close(p[0]);
  if (p[1] >= 0) close(p[1]);
  p[0] = p[1] = -1;
}

static int posix_buf_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
  if (*len + n > *cap) {
    size_t ncap = *cap ? *cap * 2 : 4096;
    char *nbuf;
    while (ncap < *len + n) ncap *= 2;
    nbuf = realloc(*buf, ncap);
    if (nbuf == NULL) return -1;
    *buf = nbuf;
    *cap = ncap;
  }
  memcpy(*buf + *len, data, n);
  *len += n;
  return 0;
}

static int posix_spawn_impl(const MrbbcUvChildOpts *opts, int in_p[2], int out_p[2], int err_p[2], int *out_pid) {
  int exec_p[2] = {-1, -1};
  pid_t child;
  int child_err = 0;
  ssize_t r;

  if (pipe(exec_p) != 0) return FAIL();
  if (posix_set_cloexec(exec_p[0]) != 0 || posix_set_cloexec(exec_p[1]) != 0) {
    int e = FAIL();
    posix_close_pair(exec_p);
    return e;
  }

  child = fork();
  if (child < 0) {
    int e = FAIL();
    posix_close_pair(exec_p);
    return e;
  }
  if (child == 0) {
    int e;
    close(exec_p[0]);
    if (in_p[0] >= 0) {
      if (in_p[0] != 0 && dup2(in_p[0], 0) < 0) goto child_fail;
      posix_close_pair(in_p);
    } else if (opts->in_fd != 0 && dup2(opts->in_fd, 0) < 0) goto child_fail;
    if (out_p[1] >= 0) {
      if (out_p[1] != 1 && dup2(out_p[1], 1) < 0) goto child_fail;
    } else if (opts->out_fd >= 0 && opts->out_fd != 1) {
      if (dup2(opts->out_fd, 1) < 0) goto child_fail;
    }
    if (opts->err_mode == MRBBC_UV_TO_OUT) {
      if (dup2(1, 2) < 0) goto child_fail;
    } else if (err_p[1] >= 0) {
      if (err_p[1] != 2 && dup2(err_p[1], 2) < 0) goto child_fail;
    } else if (opts->err_fd >= 0 && opts->err_fd != 2) {
      if (dup2(opts->err_fd, 2) < 0) goto child_fail;
    }
    if (out_p[0] >= 0) posix_close_pair(out_p);
    if (err_p[0] >= 0) posix_close_pair(err_p);
    if (opts->cwd != NULL && chdir(opts->cwd) != 0) goto child_fail;
    if (opts->env != NULL) environ = opts->env;
    execvp(opts->file, opts->args);
  child_fail:
    e = errno;
    while (write(exec_p[1], &e, sizeof e) < 0 && errno == EINTR) {}
    _exit(127);
  }

  close(exec_p[1]);
  do {
    r = read(exec_p[0], &child_err, sizeof child_err);
  } while (r < 0 && errno == EINTR);
  close(exec_p[0]);
  if (r > 0) {
    int ws;
    while (waitpid(child, &ws, 0) < 0 && errno == EINTR) {}
    return -child_err;
  }
  *out_pid = (int)child;
  return 0;
}

int mrbbc_uv_child_run(const MrbbcUvChildOpts *opts, MrbbcUvCapture *cap, int *pid, int *status) {
  int in_p[2] = {-1, -1}, out_p[2] = {-1, -1}, err_p[2] = {-1, -1};
  int child = -1, err = 0, ws = 0;
  size_t in_pos = 0, out_cap = 0, err_cap = 0;
  size_t out_len = 0, err_len = 0;
  char *out_buf = NULL, *err_buf = NULL;

  cap->out = cap->err = NULL;
  cap->out_len = cap->err_len = 0;

  if (opts->in_mode == MRBBC_UV_FEED && pipe(in_p) != 0) { err = FAIL(); goto done; }
  if (opts->out_mode == MRBBC_UV_CAPTURE && pipe(out_p) != 0) { err = FAIL(); goto done; }
  if (opts->err_mode == MRBBC_UV_CAPTURE && pipe(err_p) != 0) { err = FAIL(); goto done; }

  err = posix_spawn_impl(opts, in_p, out_p, err_p, &child);
  if (in_p[0] >= 0) { close(in_p[0]); in_p[0] = -1; }
  if (out_p[1] >= 0) { close(out_p[1]); out_p[1] = -1; }
  if (err_p[1] >= 0) { close(err_p[1]); err_p[1] = -1; }
  if (err != 0) goto done;

  if (in_p[1] >= 0) {
    if (opts->in_len == 0 || opts->in_data == NULL) {
      close(in_p[1]);
      in_p[1] = -1;
    } else {
      posix_set_nonblock(in_p[1]);
    }
  }
  if (out_p[0] >= 0) posix_set_nonblock(out_p[0]);
  if (err_p[0] >= 0) posix_set_nonblock(err_p[0]);

  while (in_p[1] >= 0 || out_p[0] >= 0 || err_p[0] >= 0) {
    struct pollfd pfds[3];
    int n = 0, in_i = -1, out_i = -1, err_i = -1, pr;
    char tmp[8192];
    if (in_p[1] >= 0) { in_i = n; pfds[n].fd = in_p[1]; pfds[n].events = POLLOUT; pfds[n].revents = 0; n++; }
    if (out_p[0] >= 0) { out_i = n; pfds[n].fd = out_p[0]; pfds[n].events = POLLIN; pfds[n].revents = 0; n++; }
    if (err_p[0] >= 0) { err_i = n; pfds[n].fd = err_p[0]; pfds[n].events = POLLIN; pfds[n].revents = 0; n++; }
    do {
      pr = poll(pfds, (nfds_t)n, -1);
    } while (pr < 0 && errno == EINTR);
    if (pr < 0) { err = FAIL(); break; }

    if (in_i >= 0 && (pfds[in_i].revents & (POLLOUT | POLLERR | POLLHUP))) {
      ssize_t w = write(in_p[1], opts->in_data + in_pos, opts->in_len - in_pos);
      if (w > 0) {
        in_pos += (size_t)w;
        if (in_pos >= opts->in_len) { close(in_p[1]); in_p[1] = -1; }
      } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        close(in_p[1]); in_p[1] = -1; /* child closed stdin early (EPIPE, etc.) */
      }
    }
    if (out_i >= 0 && (pfds[out_i].revents & (POLLIN | POLLERR | POLLHUP))) {
      ssize_t r = read(out_p[0], tmp, sizeof tmp);
      if (r > 0) {
        if (posix_buf_append(&out_buf, &out_len, &out_cap, tmp, (size_t)r) != 0) { err = -ENOMEM; break; }
      } else if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        close(out_p[0]); out_p[0] = -1;
      }
    }
    if (err_i >= 0 && (pfds[err_i].revents & (POLLIN | POLLERR | POLLHUP))) {
      ssize_t r = read(err_p[0], tmp, sizeof tmp);
      if (r > 0) {
        if (posix_buf_append(&err_buf, &err_len, &err_cap, tmp, (size_t)r) != 0) { err = -ENOMEM; break; }
      } else if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        close(err_p[0]); err_p[0] = -1;
      }
    }
  }

  posix_close_pair(in_p);
  posix_close_pair(out_p);
  posix_close_pair(err_p);
  while (waitpid(child, &ws, 0) < 0) {
    if (errno != EINTR) { err = FAIL(); break; }
  }
  if (err == 0) {
    cap->out = out_buf;
    cap->out_len = out_len;
    cap->err = err_buf;
    cap->err_len = err_len;
    out_buf = err_buf = NULL;
    if (pid != NULL) *pid = child;
    if (status != NULL) *status = posix_wait_status(ws);
  }

done:
  posix_close_pair(in_p);
  posix_close_pair(out_p);
  posix_close_pair(err_p);
  free(out_buf);
  free(err_buf);
  return err;
}

int mrbbc_uv_child_spawn(const MrbbcUvChildOpts *opts, int *pid) {
  int none[2] = {-1, -1};
  return posix_spawn_impl(opts, none, none, none, pid);
}

int mrbbc_uv_child_wait(int pid, int nohang, int *done_pid, int *status) {
  int ws = 0;
  pid_t r;
  do {
    r = waitpid((pid_t)pid, &ws, nohang ? WNOHANG : 0);
  } while (r < 0 && errno == EINTR);
  if (r < 0) return errno == ECHILD ? 1 : FAIL();
  if (r == 0) {
    if (done_pid != NULL) *done_pid = 0;
    if (status != NULL) *status = 0;
    return 0;
  }
  if (done_pid != NULL) *done_pid = (int)r;
  if (status != NULL) *status = posix_wait_status(ws);
  return 0;
}
#endif

int mrbbc_uv_getpid(void) { return (int)getpid(); }

char **mrbbc_uv_env_merge(char *const *names, char *const *values, long n, int clear) {
  long count = 0, used = 0, i, k;
  char **env;
  if (!clear && environ != NULL)
    while (environ[count] != NULL) count++;
  env = calloc((size_t)count + (size_t)n + 1, sizeof *env);
  if (env == NULL) return NULL;
  for (i = 0; !clear && i < count; i++) {
    const char *eq = strchr(environ[i], '=');
    size_t a = eq != NULL ? (size_t)(eq - environ[i]) : strlen(environ[i]);
    for (k = 0; k < n; k++)
      if (strlen(names[k]) == a && strncmp(names[k], environ[i], a) == 0) break;
    if (k < n) continue;
    env[used] = malloc(strlen(environ[i]) + 1);
    if (env[used] == NULL) break;
    strcpy(env[used], environ[i]);
    used++;
  }
  for (k = 0; k < n; k++) {
    size_t a, b;
    long j;
    if (values[k] == NULL) continue;
    for (j = k + 1; j < n; j++)
      if (strcmp(names[j], names[k]) == 0) break;
    if (j < n) continue; /* a later one of the same name wins */
    a = strlen(names[k]);
    b = strlen(values[k]);
    env[used] = malloc(a + b + 2);
    if (env[used] == NULL) break;
    memcpy(env[used], names[k], a);
    env[used][a] = '=';
    memcpy(env[used] + a + 1, values[k], b + 1);
    used++;
  }
  return env;
}

void mrbbc_uv_env_free(char **env) {
  long i;
  if (env == NULL) return;
  for (i = 0; env[i] != NULL; i++) free(env[i]);
  free(env);
}

/* the same rule as mrbrt_uv.c's (CRuby's rb_exec_fillarg) */
int mrbbc_uv_needs_shell(const char *cmd) {
  static const char *const sh_cmds[] = {"!", ".", ":", "break", "case", "continue", "do", "done", "elif", "else", "esac",
                                        "eval", "exec", "exit", "export", "fi", "for", "if", "in", "readonly", "return",
                                        "set", "shift", "then", "times", "trap", "unset", "until", "while"};
  const char *p, *first = NULL;
  size_t first_len = 0, i;
  for (p = cmd; *p != '\0'; p++) {
    if (*p == ' ' || *p == '\t') {
      if (first != NULL && first_len == 0) first_len = (size_t)(p - first);
    } else if (first == NULL) first = p;
    if (strchr("*?{}[]<>()~&|\\$;'`\"\n#", *p) != NULL) return 1;
    if (first_len == 0) {
      if (*p == '=') return 1;
      if (*p == '/') first_len = 0x100;
    }
  }
  if (first == NULL) return 0;
  if (first_len == 0) first_len = strlen(first);
  for (i = 0; i < sizeof sh_cmds / sizeof sh_cmds[0]; i++)
    if (strlen(sh_cmds[i]) == first_len && strncmp(sh_cmds[i], first, first_len) == 0) return 1;
  return 0;
}

const char *mrbbc_uv_signal_name(int sig) {
  static const struct { int sig; const char *name; } names[] = {
      {SIGHUP, "HUP"}, {SIGINT, "INT"}, {SIGQUIT, "QUIT"}, {SIGILL, "ILL"}, {SIGTRAP, "TRAP"}, {SIGABRT, "ABRT"},
      {SIGBUS, "BUS"}, {SIGFPE, "FPE"}, {SIGKILL, "KILL"}, {SIGUSR1, "USR1"}, {SIGSEGV, "SEGV"}, {SIGUSR2, "USR2"},
      {SIGPIPE, "PIPE"}, {SIGALRM, "ALRM"}, {SIGTERM, "TERM"}, {SIGCHLD, "CHLD"}, {SIGCONT, "CONT"}, {SIGSTOP, "STOP"},
      {SIGTSTP, "TSTP"}, {SIGTTIN, "TTIN"}, {SIGTTOU, "TTOU"}, {SIGURG, "URG"}, {SIGXCPU, "XCPU"}, {SIGXFSZ, "XFSZ"},
      {SIGVTALRM, "VTALRM"}, {SIGPROF, "PROF"}, {SIGWINCH, "WINCH"}, {SIGSYS, "SYS"}, {0, NULL}};
  size_t i;
  for (i = 0; names[i].name != NULL; i++)
    if (names[i].sig == sig) return names[i].name;
  return NULL;
}

/* the errno names the runtime raises as Errno classes (those of libuv's UV_ERRNO_MAP that a POSIX host has) */
static const struct { int code; const char *name; } errno_names[] = {
    {E2BIG, "E2BIG"}, {EACCES, "EACCES"}, {EADDRINUSE, "EADDRINUSE"}, {EADDRNOTAVAIL, "EADDRNOTAVAIL"},
    {EAFNOSUPPORT, "EAFNOSUPPORT"}, {EAGAIN, "EAGAIN"}, {EALREADY, "EALREADY"}, {EBADF, "EBADF"}, {EBUSY, "EBUSY"},
    {ECANCELED, "ECANCELED"}, {ECONNABORTED, "ECONNABORTED"}, {ECONNREFUSED, "ECONNREFUSED"},
    {ECONNRESET, "ECONNRESET"}, {EDESTADDRREQ, "EDESTADDRREQ"}, {EEXIST, "EEXIST"}, {EFAULT, "EFAULT"},
    {EFBIG, "EFBIG"}, {EHOSTUNREACH, "EHOSTUNREACH"}, {EINTR, "EINTR"}, {EINVAL, "EINVAL"}, {EIO, "EIO"},
    {EISCONN, "EISCONN"}, {EISDIR, "EISDIR"}, {ELOOP, "ELOOP"}, {EMFILE, "EMFILE"}, {EMSGSIZE, "EMSGSIZE"},
    {ENAMETOOLONG, "ENAMETOOLONG"}, {ENETDOWN, "ENETDOWN"}, {ENETUNREACH, "ENETUNREACH"}, {ENFILE, "ENFILE"},
    {ENOBUFS, "ENOBUFS"}, {ENODEV, "ENODEV"}, {ENOENT, "ENOENT"}, {ENOMEM, "ENOMEM"}, {ENOSPC, "ENOSPC"},
    {ENOSYS, "ENOSYS"}, {ENOTCONN, "ENOTCONN"}, {ENOTDIR, "ENOTDIR"}, {ENOTEMPTY, "ENOTEMPTY"},
    {ENOTSOCK, "ENOTSOCK"}, {ENOTSUP, "ENOTSUP"}, {EOVERFLOW, "EOVERFLOW"}, {EPERM, "EPERM"}, {EPIPE, "EPIPE"},
    {EPROTO, "EPROTO"}, {EPROTONOSUPPORT, "EPROTONOSUPPORT"}, {EPROTOTYPE, "EPROTOTYPE"}, {ERANGE, "ERANGE"},
    {EROFS, "EROFS"}, {ESPIPE, "ESPIPE"}, {ESRCH, "ESRCH"}, {ETIMEDOUT, "ETIMEDOUT"}, {ETXTBSY, "ETXTBSY"},
    {EXDEV, "EXDEV"}, {EMLINK, "EMLINK"}, {ENXIO, "ENXIO"}, {ENOTTY, "ENOTTY"}, {EILSEQ, "EILSEQ"}, {0, NULL}};

const char *mrbbc_uv_error(int code) { return strerror(-code); }

const char *mrbbc_uv_error_name(int code) {
  size_t i;
  for (i = 0; errno_names[i].name != NULL; i++)
    if (errno_names[i].code == -code) return errno_names[i].name;
  return "UNKNOWN";
}

int mrbbc_uv_errno_known(const char *name) {
  size_t i;
  for (i = 0; errno_names[i].name != NULL; i++)
    if (strcmp(errno_names[i].name, name) == 0) return 1;
  return strcmp(name, "ECHILD") == 0;
}

int mrbbc_uv_symlink(const char *from, const char *to) { return symlink(from, to) == 0 ? 0 : FAIL(); }
int mrbbc_uv_link(const char *from, const char *to) { return link(from, to) == 0 ? 0 : FAIL(); }
int mrbbc_uv_writable_dir(const char *path) {
  struct stat st;
  return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && access(path, W_OK) == 0;
}
int mrbbc_uv_mkdtemp(char *tmpl) { return mkdtemp(tmpl) != NULL ? 0 : FAIL(); }
int mrbbc_uv_dup(int fd) {
  int r = dup(fd);
  return r < 0 ? FAIL() : r;
}
int mrbbc_uv_dup2(int oldfd, int newfd) { return dup2(oldfd, newfd) < 0 ? FAIL() : 0; }
int mrbbc_uv_exec(const MrbbcUvChildOpts *opts) {
  if (opts->cwd != NULL && chdir(opts->cwd) != 0) return -errno;
  if (opts->in_fd != 0 && dup2(opts->in_fd, 0) < 0) return -errno;
  if (opts->out_fd != 1 && dup2(opts->out_fd, 1) < 0) return -errno;
  if (opts->err_fd != 2 && dup2(opts->err_fd, 2) < 0) return -errno;
  if (opts->env != NULL) environ = opts->env;
  execvp(opts->file, opts->args);
  return -errno;
}

int mrbbc_uv_readlink(const char *path, char **out) {
  size_t cap = 256;
  *out = NULL;
  for (;;) {
    char *buf = malloc(cap);
    ssize_t n;
    if (buf == NULL) return -ENOMEM;
    n = readlink(path, buf, cap);
    if (n < 0) {
      int e = FAIL();
      free(buf);
      return e;
    }
    if ((size_t)n < cap) {
      buf[n] = '\0';
      *out = buf;
      return 0;
    }
    free(buf);
    cap *= 2;
  }
}
long mrbbc_uv_write_pipe(int fd, const char *data, unsigned int size) {
#ifdef __PSP__ /* (no signals, so no SIGPIPE to keep away) */
  return mrbbc_uv_write(fd, data, size);
#else
  struct sigaction ignore, saved;
  long result;
  memset(&ignore, 0, sizeof ignore);
  ignore.sa_handler = SIG_IGN;
  sigemptyset(&ignore.sa_mask);
  sigaction(SIGPIPE, &ignore, &saved);
  result = mrbbc_uv_write(fd, data, size);
  sigaction(SIGPIPE, &saved, NULL);
  return result;
#endif
}
int mrbbc_uv_fd_flags(int fd) {
  int r = fcntl(fd, F_GETFL);
  return r < 0 ? -errno : r;
}
int mrbbc_uv_env_set(const char *name, const char *value) {
  return (value != NULL ? setenv(name, value, 1) : unsetenv(name)) != 0 ? -errno : 0;
}
int mrbbc_uv_syscall(const long *args, int n, long *result) {
#ifdef __linux__
  long a[7] = {0, 0, 0, 0, 0, 0, 0};
  int i;
  for (i = 0; i < n && i < 7; i++) a[i] = args[i];
  *result = syscall(a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
  return *result == -1 ? -errno : 0;
#else
  (void)args; (void)n; (void)result;
  return -ENOSYS;
#endif
}
#ifdef MRBBC_POSIX_NO_CHILD
int mrbbc_uv_pipe(int fds[2]) { (void)fds; return -ENOSYS; }
int mrbbc_uv_fork(void) { return -ENOSYS; }
int mrbbc_uv_can_fork(void) { return 0; }
#else
int mrbbc_uv_pipe(int fds[2]) {
  if (pipe(fds) != 0) return FAIL();
  if (posix_set_cloexec(fds[0]) != 0 || posix_set_cloexec(fds[1]) != 0) {
    int e = FAIL();
    posix_close_pair(fds);
    return e;
  }
  return 0;
}
int mrbbc_uv_fork(void) {
  pid_t pid = fork();
  return pid < 0 ? FAIL() : (int)pid;
}
int mrbbc_uv_can_fork(void) { return 1; }
#endif

/* (no sockets on a host without libuv: Emscripten's) */
int mrbbc_uv_resolve(const char *host, char ips[MRBBC_UV_ADDRS][MRBBC_UV_ADDR]) { (void)host; (void)ips; return -1; }
int mrbbc_uv_tcp_connect(const char *ip, int port, double timeout) { (void)ip; (void)port; (void)timeout; return -ENOSYS; }
long mrbbc_uv_recv(int fd, char *data, long size) { (void)fd; (void)data; (void)size; return -ENOSYS; }
long mrbbc_uv_send(int fd, const char *data, long size) { (void)fd; (void)data; (void)size; return -ENOSYS; }
int mrbbc_uv_wait(int fd, int writing, double timeout) { (void)fd; (void)writing; (void)timeout; return -ENOSYS; }
int mrbbc_uv_sock_pipe(int fds[2]) { (void)fds; return -ENOSYS; }
int mrbbc_uv_unix_listen(const char *path) { (void)path; return -ENOSYS; }
int mrbbc_uv_unix_connect(const char *path, double timeout) { (void)path; (void)timeout; return -ENOSYS; }
int mrbbc_uv_accept(int fd) { (void)fd; return -ENOSYS; }
int mrbbc_uv_socketpair(int fds[2]) { (void)fds; return -ENOSYS; }
int mrbbc_uv_shutdown(int fd, int how) { (void)fd; (void)how; return -ENOSYS; }
int mrbbc_uv_popen(char **argv, char **env, const int fds[3], int pgroup, const char *cwd) {
  (void)argv; (void)env; (void)fds; (void)pgroup; (void)cwd;
  return -ENOSYS;
}
int mrbbc_uv_kill(int pid, int sig) { (void)pid; (void)sig; return -ENOSYS; }
int mrbbc_uv_waitpid(int pid, int *raw) { (void)pid; (void)raw; return -ENOSYS; }
int mrbbc_uv_setsockopt(int fd, int level, int option, int value) {
  (void)fd; (void)level; (void)option; (void)value;
  return -ENOSYS;
}
