/* Synchronous Ruby operations on libuv. NULL callbacks complete before returning, so no Ruby stack/GC pointer escapes.
 * Every filesystem request is cleaned on success and failure. No event loop or worker callback owns a Ruby value. */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1 /* flock, SIGWINCH: what POSIX has not */
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1 /* flock(2) and the LOCK_ constants (not POSIX) */
#endif
#include "mrbrt_uv.h"
#include <uv.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <signal.h>
#ifndef _WIN32
#include <sys/file.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <unistd.h>
#endif

int mrbbc_uv_open(const char *path, int writing) {
  uv_fs_t req;
  int flags = writing ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY;
  int result = uv_fs_open(NULL, &req, path, flags, 0666, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_open_at(const char *path, long long offset) {
#ifdef _WIN32
  (void)path;
  (void)offset;
  return UV_ENOSYS;
#else
  uv_fs_t req;
  int fd = uv_fs_open(NULL, &req, path, O_WRONLY | O_CREAT, 0666, NULL);
  uv_fs_req_cleanup(&req);
  if (fd >= 0 && lseek(fd, (off_t)offset, SEEK_SET) < 0) {
    int e = uv_translate_sys_error(errno);
    close(fd);
    return e;
  }
  return fd;
#endif
}

int mrbbc_uv_close(int fd) {
  uv_fs_t req;
  int result = uv_fs_close(NULL, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

long mrbbc_uv_read(int fd, char *data, unsigned int size) {
  uv_fs_t req;
  uv_buf_t buf = uv_buf_init(data, size);
  long result = (long)uv_fs_read(NULL, &req, fd, &buf, 1, -1, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

long mrbbc_uv_write(int fd, const char *data, unsigned int size) {
  uv_fs_t req;
  uv_buf_t buf = uv_buf_init((char *)data, size);
  long result = (long)uv_fs_write(NULL, &req, fd, &buf, 1, -1, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_test(const char *path, const char *method) {
  uv_fs_t req;
  int result;
  if (strcmp(method, "executable?") == 0 || strcmp(method, "readable?") == 0 || strcmp(method, "writable?") == 0) {
    result = uv_fs_access(NULL, &req, path, method[0] == 'r' ? 4 /* R_OK */ : method[0] == 'w' ? 2 /* W_OK */ : 1 /* X_OK */, NULL);
    uv_fs_req_cleanup(&req);
    return result == 0;
  }
  result = uv_fs_stat(NULL, &req, path, NULL);
  if (result == 0) {
    if (strcmp(method, "file?") == 0) result = S_ISREG(req.statbuf.st_mode) ? 1 : 0;
    else if (strcmp(method, "directory?") == 0) result = S_ISDIR(req.statbuf.st_mode) ? 1 : 0;
    else result = 1;
  } else result = 0;
  uv_fs_req_cleanup(&req);
  return result;
}

/* open(2) of a path with the flags and the permission bits (File.open's mode, or the flags of File::CREAT | File::RDWR ...):
 * the fd, or a negative error code. */
int mrbbc_uv_open_flags(const char *path, int flags, int perm) {
  uv_fs_t req;
  int result = uv_fs_open(NULL, &req, path, flags, perm, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

/* The open(2) flags of File.open's mode letters: 'r', 'w' or 'a', and '+' (both ways); -1 for another letter. */
int mrbbc_uv_mode_flags(char kind, int plus) {
  int rw = plus ? O_RDWR : kind == 'r' ? O_RDONLY : O_WRONLY;
  if (kind == 'r') return rw;
  if (kind == 'w') return rw | O_CREAT | O_TRUNC;
  if (kind == 'a') return rw | O_CREAT | O_APPEND;
  return -1;
}

/* Whether open(2) flags read (1), write (2) or both (3). */
int mrbbc_uv_flags_access(int flags) {
  int acc = flags & O_ACCMODE;
  return acc == O_RDONLY ? 1 : acc == O_WRONLY ? 2 : 3;
}

/* File's constants of open(2) and flock(2) (File::CREAT, File::LOCK_EX, ...): 1 and *value, or 0 for another name. The
 * values are the host's, as CRuby's are. */
int mrbbc_uv_file_const(const char *name, long *value) {
  static const struct { const char *name; long value; } consts[] = {
      {"RDONLY", O_RDONLY}, {"WRONLY", O_WRONLY}, {"RDWR", O_RDWR}, {"CREAT", O_CREAT}, {"EXCL", O_EXCL},
      {"TRUNC", O_TRUNC}, {"APPEND", O_APPEND}, {"NONBLOCK", O_NONBLOCK},
#ifndef _WIN32
      {"LOCK_SH", LOCK_SH}, {"LOCK_EX", LOCK_EX}, {"LOCK_NB", LOCK_NB}, {"LOCK_UN", LOCK_UN},
#endif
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

/* stat (follow 1) or lstat of a path: 0 with the size and the kind (MRBBC_UV_FILE, _DIR, _LINK or _OTHER), or a negative
 * error code. */
int mrbbc_uv_stat(const char *path, int follow, long long *size, int *kind) {
  uv_fs_t req;
  int result = follow ? uv_fs_stat(NULL, &req, path, NULL) : uv_fs_lstat(NULL, &req, path, NULL);
  if (result == 0) {
    unsigned long mode = (unsigned long)req.statbuf.st_mode;
    *size = (long long)req.statbuf.st_size;
    *kind = S_ISREG(mode) ? MRBBC_UV_FILE : S_ISDIR(mode) ? MRBBC_UV_DIR :
#ifdef S_ISLNK
            S_ISLNK(mode) ? MRBBC_UV_LINK :
#endif
            MRBBC_UV_OTHER;
  }
  uv_fs_req_cleanup(&req);
  return result;
}

/* stat (follow 1) or lstat of a path for File.stat and File::Stat: 0 with the size, the kind (as mrbbc_uv_stat's) and the
 * access, modification and status change times (times: seconds and nanoseconds of each, in that order), or a negative error
 * code. */
int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6], long long meta[6]) {
  uv_fs_t req;
  int result = follow ? uv_fs_stat(NULL, &req, path, NULL) : uv_fs_lstat(NULL, &req, path, NULL);
  if (result == 0) {
    unsigned long mode = (unsigned long)req.statbuf.st_mode;
    *size = (long long)req.statbuf.st_size;
    *kind = S_ISREG(mode) ? MRBBC_UV_FILE : S_ISDIR(mode) ? MRBBC_UV_DIR :
#ifdef S_ISLNK
            S_ISLNK(mode) ? MRBBC_UV_LINK :
#endif
            MRBBC_UV_OTHER;
    times[0] = (long long)req.statbuf.st_atim.tv_sec;
    times[1] = (long long)req.statbuf.st_atim.tv_nsec;
    times[2] = (long long)req.statbuf.st_mtim.tv_sec;
    times[3] = (long long)req.statbuf.st_mtim.tv_nsec;
    times[4] = (long long)req.statbuf.st_ctim.tv_sec;
    times[5] = (long long)req.statbuf.st_ctim.tv_nsec;
    if (meta != NULL) {
      meta[0] = (long long)req.statbuf.st_dev;
      meta[1] = (long long)req.statbuf.st_ino;
      meta[2] = (long long)req.statbuf.st_nlink;
      meta[3] = (long long)req.statbuf.st_uid;
      meta[4] = (long long)req.statbuf.st_gid;
      meta[5] = (long long)req.statbuf.st_mode;
    }
  }
  uv_fs_req_cleanup(&req);
  return result;
}

/* utime of a path (File.utime): the access and modification times in seconds since the Epoch (libuv's doubles: whole
 * seconds and the fractions a double holds are exact). 0 or a negative error code. */
int mrbbc_uv_utime(const char *path, double atime, double mtime) {
  uv_fs_t req;
  int result = uv_fs_utime(NULL, &req, path, atime, mtime, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

/* unlink, rmdir, mkdir, rename, chmod and fchmod, fsync: 0 or a negative error code. */
int mrbbc_uv_unlink(const char *path) {
  uv_fs_t req;
  int result = uv_fs_unlink(NULL, &req, path, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_rmdir(const char *path) {
  uv_fs_t req;
  int result = uv_fs_rmdir(NULL, &req, path, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_mkdir(const char *path, int mode) {
  uv_fs_t req;
  int result = uv_fs_mkdir(NULL, &req, path, mode, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_rename(const char *from, const char *to) {
  uv_fs_t req;
  int result = uv_fs_rename(NULL, &req, from, to, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

/* realpath(3) of path through libuv: a malloc'd String in *out (the caller frees it), or a negative error code. */
int mrbbc_uv_realpath(const char *path, char **out) {
  uv_fs_t req;
  int result = uv_fs_realpath(NULL, &req, path, NULL);
  *out = NULL;
  if (result >= 0) {
    const char *p = req.ptr;
    *out = malloc(strlen(p) + 1);
    if (*out == NULL) result = UV_ENOMEM;
    else strcpy(*out, p);
  }
  uv_fs_req_cleanup(&req);
  return result < 0 ? result : 0;
}

/* readlink(2) of path through libuv: as mrbbc_uv_realpath */
int mrbbc_uv_readlink(const char *path, char **out) {
  uv_fs_t req;
  int result = uv_fs_readlink(NULL, &req, path, NULL);
  *out = NULL;
  if (result >= 0) {
    const char *p = req.ptr;
    *out = malloc(strlen(p) + 1);
    if (*out == NULL) result = UV_ENOMEM;
    else strcpy(*out, p);
  }
  uv_fs_req_cleanup(&req);
  return result < 0 ? result : 0;
}

int mrbbc_uv_pipe(int fds[2]) { return uv_pipe(fds, 0, 0); }

int mrbbc_uv_chmod(const char *path, int mode) {
  uv_fs_t req;
  int result = uv_fs_chmod(NULL, &req, path, mode, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_fchmod(int fd, int mode) {
  uv_fs_t req;
  int result = uv_fs_fchmod(NULL, &req, fd, mode, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_fsync(int fd) {
  uv_fs_t req;
  int result = uv_fs_fsync(NULL, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

/* copy a file's bytes (FileUtils.cp), the destination created or truncated; one that was there keeps its mode, as in Ruby,
 * where libuv gives it the source's */
int mrbbc_uv_copyfile(const char *from, const char *to) {
  uv_fs_t req;
  int had = uv_fs_stat(NULL, &req, to, NULL) == 0;
  int mode = had ? (int)(req.statbuf.st_mode & 07777) : 0;
  int result;
  uv_fs_req_cleanup(&req);
  result = uv_fs_copyfile(NULL, &req, from, to, 0, NULL);
  uv_fs_req_cleanup(&req);
  if (result == 0 && had) {
    result = uv_fs_chmod(NULL, &req, to, mode, NULL);
    uv_fs_req_cleanup(&req);
  }
  return result;
}

/* the file's access and modification times set to now (FileUtils.touch) */
int mrbbc_uv_touch_now(const char *path) {
  uv_fs_t req;
  uv_timeval64_t now;
  int result = uv_gettimeofday(&now);
  if (result != 0) return result;
  result = uv_fs_utime(NULL, &req, path, (double)now.tv_sec + now.tv_usec / 1e6, (double)now.tv_sec + now.tv_usec / 1e6, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

/* flock(2): 0, 1 when LOCK_NB found the lock held (EWOULDBLOCK), or a negative error code. */
int mrbbc_uv_flock(int fd, int op) {
#ifdef _WIN32
  (void)fd; (void)op;
  return UV_ENOSYS;
#else
  if (flock(fd, op) == 0) return 0;
  if (errno == EWOULDBLOCK) return 1;
  return uv_translate_sys_error(errno);
#endif
}

/* The working directory into buf (NUL-terminated): 0, or a negative error code. */
int mrbbc_uv_cwd(char *buf, size_t size) {
  size_t n = size;
  return uv_cwd(buf, &n);
}

/* The names in a directory but . and .. (in the directory's order), each NUL-terminated one after another in a malloc'd
 * block (*names, which the caller frees), with their kinds (*kinds, malloc'd; MRBBC_UV_FILE, _DIR, _LINK, _OTHER or
 * MRBBC_UV_UNKNOWN): the count, or a negative error code. */
long mrbbc_uv_scandir(const char *path, char **names, int **kinds) {
  uv_fs_t req;
  uv_dirent_t ent;
  size_t used = 0, cap = 64;
  long count = 0, cap_k = 8;
  int result = uv_fs_scandir(NULL, &req, path, 0, NULL);
  char *buf;
  int *k;
  if (result < 0) {
    uv_fs_req_cleanup(&req);
    return result;
  }
  buf = malloc(cap);
  k = malloc((size_t)cap_k * sizeof *k);
  if (buf == NULL || k == NULL) {
    free(buf);
    free(k);
    uv_fs_req_cleanup(&req);
    return UV_ENOMEM;
  }
  while (uv_fs_scandir_next(&req, &ent) != UV_EOF) {
    size_t len = strlen(ent.name) + 1;
    if (used + len > cap) {
      char *grown;
      while (used + len > cap) cap *= 2;
      grown = realloc(buf, cap);
      if (grown == NULL) {
        free(buf);
        free(k);
        uv_fs_req_cleanup(&req);
        return UV_ENOMEM;
      }
      buf = grown;
    }
    if (count == cap_k) {
      int *grown = realloc(k, (size_t)(cap_k *= 2) * sizeof *k);
      if (grown == NULL) {
        free(buf);
        free(k);
        uv_fs_req_cleanup(&req);
        return UV_ENOMEM;
      }
      k = grown;
    }
    memcpy(buf + used, ent.name, len);
    used += len;
    k[count++] = ent.type == UV_DIRENT_FILE ? MRBBC_UV_FILE : ent.type == UV_DIRENT_DIR ? MRBBC_UV_DIR :
                 ent.type == UV_DIRENT_LINK ? MRBBC_UV_LINK : ent.type == UV_DIRENT_UNKNOWN ? MRBBC_UV_UNKNOWN : MRBBC_UV_OTHER;
  }
  uv_fs_req_cleanup(&req);
  *names = buf;
  *kinds = k;
  return count;
}

/* Whether a name matches one component of a glob pattern (fnmatch(3); a leading dot only matches a dot in the pattern). */
int mrbbc_uv_fnmatch(const char *pattern, const char *name) { return fnmatch(pattern, name, FNM_PERIOD) == 0; }

/* ---- child processes ----
 * Every child is spawned on libuv's default loop, which no Ruby value is attached to: a child's record (UvChild) stays in
 * uv_children from its spawn until a wait takes its status, so a child that ends while the loop runs for another one keeps
 * its status. A wait runs the loop one turn at a time (UV_RUN_ONCE) until the child has exited and its handle is closed;
 * mrbbc_uv_child_run also until its pipes have reached EOF and are closed. */
typedef struct UvChild {
  uv_process_t proc;
  int pid, exited, closed, status;
  int forked; /* mrbbc_uv_fork's: proc is no handle, and waitpid(2) tells its end */
  struct UvChild *next;
} UvChild;
static UvChild *uv_children;
/* The default loop, and whether this process has asked for it: making it costs a child of fork more than the call (libuv
 * 1.45 to 1.48 start an io_uring whose kernel thread polls on a processor of its own), and a process that never spawned
 * has no loop for uv_loop_fork to renew. */
static int uv_loop_asked;
static uv_loop_t *uv_the_loop(void) {
  uv_loop_asked = 1;
  return uv_default_loop();
}

typedef struct {
  uv_pipe_t pipe;
  char *buf;
  size_t len, cap;
  int closed;
} UvReader;

typedef struct {
  uv_pipe_t pipe;
  uv_write_t req;
  int closed;
} UvWriter;

static void child_closed(uv_handle_t *h) { ((UvChild *)h)->closed = 1; }

/* the wait status the host's waitpid(2) gives: the exit code in bits 8..15, or the signal in bits 0..6 */
static void child_exited(uv_process_t *p, int64_t exit_status, int term_signal) {
  UvChild *c = (UvChild *)p;
  c->exited = 1;
  c->status = term_signal != 0 ? (term_signal & 0x7f) : (int)((exit_status & 0xff) << 8);
  uv_close((uv_handle_t *)p, child_closed);
}

static void reader_closed(uv_handle_t *h) { ((UvReader *)h)->closed = 1; }
static void writer_closed(uv_handle_t *h) { ((UvWriter *)h)->closed = 1; }

static void reader_alloc(uv_handle_t *h, size_t suggested, uv_buf_t *buf) {
  (void)h;
  buf->base = malloc(suggested);
  buf->len = buf->base != NULL ? suggested : 0;
}

static void reader_read(uv_stream_t *s, ssize_t nread, const uv_buf_t *buf) {
  UvReader *r = (UvReader *)s;
  if (nread > 0) {
    if (r->len + (size_t)nread > r->cap) {
      size_t cap = r->cap ? r->cap : 256;
      char *grown;
      while (r->len + (size_t)nread > cap) cap *= 2;
      grown = realloc(r->buf, cap);
      if (grown == NULL) nread = UV_ENOMEM;
      else {
        r->buf = grown;
        r->cap = cap;
      }
    }
    if (nread > 0) {
      memcpy(r->buf + r->len, buf->base, (size_t)nread);
      r->len += (size_t)nread;
    }
  }
  free(buf->base);
  if (nread < 0 && !uv_is_closing((uv_handle_t *)s)) uv_close((uv_handle_t *)s, reader_closed);
}

static void writer_wrote(uv_write_t *req, int status) {
  (void)status; /* EPIPE: the child did not read all of its input, as Open3's ignores */
  uv_close((uv_handle_t *)req->handle, writer_closed);
}

static void close_fd(int fd) {
  uv_fs_t req;
  if (fd < 0) return;
  uv_fs_close(NULL, &req, fd, NULL);
  uv_fs_req_cleanup(&req);
}

static void child_unlink(UvChild *c) {
  UvChild **p = &uv_children;
  while (*p != NULL && *p != c) p = &(*p)->next;
  if (*p == c) *p = c->next;
  free(c);
}

/* spawn a child with the given descriptors as its 0, 1 and 2: its record (linked into uv_children), or NULL with *err set */
static UvChild *child_start(const MrbbcUvChildOpts *o, const int fds[3], int *err) {
  uv_loop_t *loop = uv_the_loop();
  uv_process_options_t opts;
  uv_stdio_container_t stdio[3];
  UvChild *c = calloc(1, sizeof *c);
  int i;
  if (c == NULL) {
    *err = UV_ENOMEM;
    return NULL;
  }
  memset(&opts, 0, sizeof opts);
  for (i = 0; i < 3; i++) {
    stdio[i].flags = UV_INHERIT_FD;
    stdio[i].data.fd = fds[i];
  }
  opts.exit_cb = child_exited;
  opts.file = o->file;
  opts.args = o->args;
  opts.env = o->env;
  opts.cwd = o->cwd;
  opts.stdio = stdio;
  opts.stdio_count = 3;
  *err = uv_spawn(loop, &c->proc, &opts);
  if (*err != 0) {
    /* the handle is initialized even when the spawn fails, and must be closed */
    uv_close((uv_handle_t *)&c->proc, child_closed);
    while (!c->closed) uv_run(loop, UV_RUN_ONCE);
    free(c);
    return NULL;
  }
  c->pid = c->proc.pid;
  c->next = uv_children;
  uv_children = c;
  return c;
}

#ifndef _WIN32
extern char **environ;
/* spawn with what libuv has no option for: a process group, and descriptors past the standard streams. It is a forked child
 * (child_reap_forked) that tells why it could not become the command through a pipe its exec closes. */
static int child_fork_exec(const MrbbcUvChildOpts *o, int *pid) {
  const int n = o->keep_n + 3;
  UvChild *c = calloc(1, sizeof *c);
  int err_p[2], e = 0, i;
  ssize_t r;
  pid_t child;
  if (c == NULL) return -ENOMEM;
  if (pipe(err_p) != 0) {
    e = -errno;
    free(c);
    return e;
  }
  fcntl(err_p[0], F_SETFD, FD_CLOEXEC);
  fcntl(err_p[1], F_SETFD, FD_CLOEXEC);
  child = fork();
  if (child == 0) {
    int from[MRBBC_UV_KEEP + 3], to[MRBBC_UV_KEEP + 3], above = 3, fd;
    to[0] = 0, to[1] = 1, to[2] = 2;
    from[0] = o->in_fd, from[1] = o->out_fd, from[2] = o->err_fd;
    for (i = 3; i < n; i++) to[i] = o->keep[i - 3][0], from[i] = o->keep[i - 3][1];
    for (i = 0; i < n; i++) if (to[i] >= above) above = to[i] + 1;
    if (o->pgroup > 0 && setpgid(0, o->pgroup - 1) != 0) goto fail;
    /* first above every descriptor the child gets, so that no dup2 below takes another's */
    if ((fd = fcntl(err_p[1], F_DUPFD_CLOEXEC, above)) < 0) goto fail;
    err_p[1] = fd;
    for (i = 0; i < n; i++)
      if ((from[i] = fcntl(from[i], F_DUPFD_CLOEXEC, above)) < 0) goto fail;
    if (o->close_others)
      for (fd = 3; fd < above; fd++) fcntl(fd, F_SETFD, FD_CLOEXEC);
    for (i = 0; i < n; i++)
      if (dup2(from[i], to[i]) < 0) goto fail;
    if (o->close_others) {
      const long most = sysconf(_SC_OPEN_MAX);
      for (fd = above; fd < (most < 0 || most > 65536 ? 65536 : most); fd++) fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    if (o->cwd != NULL && chdir(o->cwd) != 0) goto fail;
    if (o->env != NULL) environ = o->env;
    execvp(o->file, o->args);
  fail:
    e = errno;
    while (write(err_p[1], &e, sizeof e) < 0 && errno == EINTR) {}
    _exit(127);
  }
  e = child < 0 ? errno : 0;
  close(err_p[1]);
  if (child > 0) {
    do r = read(err_p[0], &e, sizeof e);
    while (r < 0 && errno == EINTR);
    if (r <= 0) e = 0;
    else while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
  }
  close(err_p[0]);
  if (e != 0) {
    free(c);
    return -e;
  }
  c->pid = (int)child;
  c->forked = 1;
  c->next = uv_children;
  uv_children = c;
  *pid = c->pid;
  return 0;
}
#endif

/* Kernel#spawn: the child's standard streams are the host's; its status waits in its record for mrbbc_uv_child_wait. 0 and
 * *pid, or a negative error code (the program not found, ...). */
int mrbbc_uv_child_spawn(const MrbbcUvChildOpts *opts, int *pid) {
  const int fds[3] = {opts->in_fd, opts->out_fd, opts->err_fd};
  int err;
#ifndef _WIN32
  if (opts->keep_n > 0 || opts->pgroup > 0 || opts->close_others) return child_fork_exec(opts, pid);
#endif
  UvChild *c = child_start(opts, fds, &err);
  if (c == NULL) return err;
  *pid = c->pid;
  return 0;
}

/* Ask whether a forked child has ended (waiting for it with BLOCK), and record its status. */
static void child_reap_forked(UvChild *c, int block) {
#ifndef _WIN32
  int status = 0;
  pid_t r;
  do {
    r = waitpid((pid_t)c->pid, &status, block ? 0 : WNOHANG);
  } while (r < 0 && errno == EINTR);
  if (r == 0) return;
  c->status = r < 0 ? 0 : WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status) << 8;
  c->exited = c->closed = 1;
#else
  (void)c; (void)block;
#endif
}

/* Process.wait(pid) (pid -1: any child spawned and not waited for): 0 with *done_pid and *status (the wait status), with
 * nohang *done_pid 0 when the child has not ended; 1 when there is no such child (ECHILD). */
int mrbbc_uv_child_wait(int pid, int nohang, int *done_pid, int *status) {
  uv_loop_t *loop = uv_the_loop();
  for (;;) {
    UvChild *c, *found = NULL;
    int any = 0, forked = 0, spawned = 0;
    for (c = uv_children; c != NULL; c = c->next) {
      if (pid != -1 && c->pid != pid) continue;
      any = 1;
      if (c->forked) forked = 1;
      else spawned = 1;
    }
    /* a forked child is no handle of the loop: with only such ones to wait for, the wait is waitpid's; beside spawned ones
     * the loop's turns poll */
    for (c = uv_children; forked && c != NULL; c = c->next) {
      if (c->forked && !c->exited && (pid == -1 || c->pid == pid)) child_reap_forked(c, pid != -1 && !nohang);
    }
    for (c = uv_children; c != NULL; c = c->next) {
      if (pid != -1 && c->pid != pid) continue;
      if (c->exited && c->closed) {
        found = c;
        break;
      }
    }
    if (!any) return 1;
    if (found != NULL) {
      *done_pid = found->pid;
      *status = found->status;
      child_unlink(found);
      return 0;
    }
    if (nohang) {
      uv_run(loop, UV_RUN_NOWAIT);
      for (c = uv_children; c != NULL; c = c->next) {
        if ((pid == -1 || c->pid == pid) && c->exited && c->closed) break;
      }
      if (c == NULL) {
        *done_pid = 0;
        return 0;
      }
      continue;
    }
    if (forked) {
      if (spawned) uv_run(loop, UV_RUN_NOWAIT);
      uv_sleep(1);
    } else uv_run(loop, UV_RUN_ONCE);
  }
}

/* Spawn a child and wait for it, its output read from pipes as opts asks (cap->out, cap->err) and its input fed from
 * opts->in_data: 0 with *pid and *status, or a negative error code when it could not be spawned (nothing to free then). */
int mrbbc_uv_child_run(const MrbbcUvChildOpts *o, MrbbcUvCapture *cap, int *pid, int *status) {
  uv_loop_t *loop = uv_the_loop();
  int in_fds[2] = {-1, -1}, out_fds[2] = {-1, -1}, err_fds[2] = {-1, -1}, fds[3] = {o->in_fd, o->out_fd, o->err_fd}, err = 0, done;
  UvReader out, errr;
  UvWriter in;
  UvChild *c;
#ifndef _WIN32
  struct sigaction ignore, saved;
#endif
  memset(&out, 0, sizeof out);
  memset(&errr, 0, sizeof errr);
  memset(&in, 0, sizeof in);
  out.closed = errr.closed = in.closed = 1;
  cap->out = cap->err = NULL;
  cap->out_len = cap->err_len = 0;
  if (o->in_mode == MRBBC_UV_FEED) err = uv_pipe(in_fds, 0, 0);
  if (err == 0 && o->out_mode == MRBBC_UV_CAPTURE) err = uv_pipe(out_fds, 0, 0);
  if (err == 0 && o->err_mode == MRBBC_UV_CAPTURE) err = uv_pipe(err_fds, 0, 0);
  if (err == 0) {
    if (in_fds[0] >= 0) fds[0] = in_fds[0];
    if (out_fds[1] >= 0) fds[1] = out_fds[1];
    fds[2] = o->err_mode == MRBBC_UV_TO_OUT && out_fds[1] >= 0 ? out_fds[1] : err_fds[1] >= 0 ? err_fds[1] : o->err_fd;
    c = child_start(o, fds, &err);
  } else c = NULL;
  /* the child's ends are the child's now */
  close_fd(in_fds[0]);
  close_fd(out_fds[1]);
  close_fd(err_fds[1]);
  if (c == NULL) {
    close_fd(in_fds[1]);
    close_fd(out_fds[0]);
    close_fd(err_fds[0]);
    return err;
  }
#ifndef _WIN32
  /* a child that ends before reading its input must not end this process (CRuby ignores SIGPIPE) */
  memset(&ignore, 0, sizeof ignore);
  ignore.sa_handler = SIG_IGN;
  sigemptyset(&ignore.sa_mask);
  sigaction(SIGPIPE, &ignore, &saved);
#endif
  if (out_fds[0] >= 0) {
    uv_pipe_init(loop, &out.pipe, 0);
    uv_pipe_open(&out.pipe, out_fds[0]);
    out.closed = 0;
    uv_read_start((uv_stream_t *)&out.pipe, reader_alloc, reader_read);
  }
  if (err_fds[0] >= 0) {
    uv_pipe_init(loop, &errr.pipe, 0);
    uv_pipe_open(&errr.pipe, err_fds[0]);
    errr.closed = 0;
    uv_read_start((uv_stream_t *)&errr.pipe, reader_alloc, reader_read);
  }
  if (in_fds[1] >= 0) {
    uv_buf_t buf = uv_buf_init((char *)o->in_data, (unsigned int)o->in_len);
    uv_pipe_init(loop, &in.pipe, 0);
    uv_pipe_open(&in.pipe, in_fds[1]);
    in.closed = 0;
    if (o->in_len == 0 || uv_write(&in.req, (uv_stream_t *)&in.pipe, &buf, 1, writer_wrote) != 0)
      uv_close((uv_handle_t *)&in.pipe, writer_closed);
  }
  do {
    done = c->exited && c->closed && out.closed && errr.closed && in.closed;
    if (!done && uv_run(loop, UV_RUN_ONCE) == 0 && !(c->exited && c->closed && out.closed && errr.closed && in.closed)) {
      /* nothing left to run: cannot happen while a handle is open */
      break;
    }
  } while (!done);
#ifndef _WIN32
  sigaction(SIGPIPE, &saved, NULL);
#endif
  *pid = c->pid;
  *status = c->status;
  child_unlink(c);
  cap->out = out.buf;
  cap->out_len = out.len;
  cap->err = errr.buf;
  cap->err_len = errr.len;
  return 0;
}

int mrbbc_uv_getpid(void) { return (int)uv_os_getpid(); }

/* The host's environment with names[i] set to values[i] (a NULL value: removed), or with clear only those: a malloc'd
 * NULL-terminated vector of "NAME=value" strings (mrbbc_uv_env_free), or NULL when out of memory. */
char **mrbbc_uv_env_merge(char *const *names, char *const *values, long n, int clear) {
  uv_env_item_t *items = NULL;
  int count = 0, i;
  long k, used = 0;
  char **env;
  if (!clear && uv_os_environ(&items, &count) != 0) return NULL;
  env = calloc((size_t)count + (size_t)n + 1, sizeof *env);
  if (env == NULL) {
    if (items != NULL) uv_os_free_environ(items, count);
    return NULL;
  }
  for (i = 0; i < count; i++) {
    size_t a = strlen(items[i].name), b = strlen(items[i].value);
    for (k = 0; k < n; k++)
      if (strcmp(names[k], items[i].name) == 0) break;
    if (k < n) continue;
    env[used] = malloc(a + b + 2);
    if (env[used] == NULL) break;
    memcpy(env[used], items[i].name, a);
    env[used][a] = '=';
    memcpy(env[used] + a + 1, items[i].value, b + 1);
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
  if (items != NULL) uv_os_free_environ(items, count);
  return env;
}

void mrbbc_uv_env_free(char **env) {
  long i;
  if (env == NULL) return;
  for (i = 0; env[i] != NULL; i++) free(env[i]);
  free(env);
}

/* Whether a command line goes through /bin/sh -c, as CRuby decides it (rb_exec_fillarg): a shell metacharacter, a '=' in
 * the first word, or a first word that is one of the shell's reserved words or special built-ins. Otherwise the words
 * (split at spaces and tabs) are the program and its arguments. */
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
      if (*p == '/') first_len = 0x100; /* a path: longer than any of sh_cmds */
    }
  }
  if (first == NULL) return 0;
  if (first_len == 0) first_len = strlen(first);
  for (i = 0; i < sizeof sh_cmds / sizeof sh_cmds[0]; i++)
    if (strlen(sh_cmds[i]) == first_len && strncmp(sh_cmds[i], first, first_len) == 0) return 1;
  return 0;
}

/* The name of a signal without its SIG prefix (Signal.signame), or NULL for another number. */
const char *mrbbc_uv_signal_name(int sig) {
  static const struct { int sig; const char *name; } names[] = {
#ifndef _WIN32
      {SIGHUP, "HUP"}, {SIGINT, "INT"}, {SIGQUIT, "QUIT"}, {SIGILL, "ILL"}, {SIGTRAP, "TRAP"}, {SIGABRT, "ABRT"},
      {SIGBUS, "BUS"}, {SIGFPE, "FPE"}, {SIGKILL, "KILL"}, {SIGUSR1, "USR1"}, {SIGSEGV, "SEGV"}, {SIGUSR2, "USR2"},
      {SIGPIPE, "PIPE"}, {SIGALRM, "ALRM"}, {SIGTERM, "TERM"}, {SIGCHLD, "CHLD"}, {SIGCONT, "CONT"}, {SIGSTOP, "STOP"},
      {SIGTSTP, "TSTP"}, {SIGTTIN, "TTIN"}, {SIGTTOU, "TTOU"}, {SIGURG, "URG"}, {SIGXCPU, "XCPU"}, {SIGXFSZ, "XFSZ"},
      {SIGVTALRM, "VTALRM"}, {SIGPROF, "PROF"}, {SIGWINCH, "WINCH"}, {SIGSYS, "SYS"},
#endif
      {0, NULL}};
  size_t i;
  for (i = 0; names[i].name != NULL; i++)
    if (names[i].sig == sig) return names[i].name;
  return NULL;
}

const char *mrbbc_uv_error(int code) { return uv_strerror(code); }
const char *mrbbc_uv_error_name(int code) { return uv_err_name(code); }

/* 1 when NAME is an Errno class the runtime knows: an error name of libuv's (UV_ERRNO_MAP, but its EAI_ names and the ones
 * without an E) or ECHILD (the runtime's own, Process.wait's), else 0 (Errno::NAME is then a NameError, as CRuby's). */
int mrbbc_uv_errno_known(const char *name) {
#define MRBBC_ERRNO_KNOWN(code, _) if (strcmp(name, #code) == 0) return #code[0] == 'E' && strncmp(#code, "EAI_", 4) != 0;
  UV_ERRNO_MAP(MRBBC_ERRNO_KNOWN)
#undef MRBBC_ERRNO_KNOWN
  return strcmp(name, "ECHILD") == 0;
}

int mrbbc_uv_symlink(const char *from, const char *to) {
  uv_fs_t req;
  int result = uv_fs_symlink(NULL, &req, from, to, 0, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_link(const char *from, const char *to) {
  uv_fs_t req;
  int result = uv_fs_link(NULL, &req, from, to, NULL);
  uv_fs_req_cleanup(&req);
  return result;
}

int mrbbc_uv_writable_dir(const char *path) {
  uv_fs_t req;
  int result = uv_fs_stat(NULL, &req, path, NULL), dir = result == 0 && S_ISDIR(req.statbuf.st_mode);
  uv_fs_req_cleanup(&req);
  if (!dir) return 0;
  result = uv_fs_access(NULL, &req, path, 2 /* W_OK */, NULL);
  uv_fs_req_cleanup(&req);
  return result == 0;
}

int mrbbc_uv_mkdtemp(char *tmpl) {
  uv_fs_t req;
  int result = uv_fs_mkdtemp(NULL, &req, tmpl, NULL);
  if (result == 0) strcpy(tmpl, req.path); /* the same length: only the XXXXXX changed */
  uv_fs_req_cleanup(&req);
  return result;
}

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
/* libuv has no exec: the calls are the host's */
int mrbbc_uv_exec(const MrbbcUvChildOpts *opts) {
  if (opts->cwd != NULL && chdir(opts->cwd) != 0) return -errno;
  if (opts->in_fd != 0 && dup2(opts->in_fd, 0) < 0) return -errno;
  if (opts->out_fd != 1 && dup2(opts->out_fd, 1) < 0) return -errno;
  if (opts->err_fd != 2 && dup2(opts->err_fd, 2) < 0) return -errno;
  if (opts->env != NULL) environ = opts->env;
  execvp(opts->file, opts->args);
  return -errno;
}
int mrbbc_uv_dup(int fd) {
  int r = dup(fd);
  return r < 0 ? -errno : r;
}
int mrbbc_uv_dup2(int oldfd, int newfd) {
  return dup2(oldfd, newfd) < 0 ? -errno : 0;
}
long mrbbc_uv_write_pipe(int fd, const char *data, unsigned int size) {
  struct sigaction ignore, saved;
  long result;
  memset(&ignore, 0, sizeof ignore);
  ignore.sa_handler = SIG_IGN;
  sigemptyset(&ignore.sa_mask);
  sigaction(SIGPIPE, &ignore, &saved);
  result = mrbbc_uv_write(fd, data, size);
  sigaction(SIGPIPE, &saved, NULL);
  return result;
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
/* The child keeps none of the parent's children, and its loop starts afresh (uv_loop_fork). The parent's record of the
 * child has no libuv handle: mrbbc_uv_child_wait asks waitpid(2) for it. */
int mrbbc_uv_fork(void) {
  UvChild *c = calloc(1, sizeof *c);
  pid_t pid;
  if (c == NULL) return -ENOMEM;
  pid = fork();
  if (pid < 0) {
    int e = -errno;
    free(c);
    return e;
  }
  if (pid == 0) {
    free(c);
    uv_children = NULL;
    if (uv_loop_asked) uv_loop_fork(uv_default_loop());
    return 0;
  }
  c->pid = (int)pid;
  c->forked = 1;
  c->next = uv_children;
  uv_children = c;
  return (int)pid;
}
int mrbbc_uv_can_fork(void) { return 1; }
#else
int mrbbc_uv_fd_flags(int fd) { (void)fd; return UV_ENOSYS; }
long mrbbc_uv_write_pipe(int fd, const char *data, unsigned int size) { return mrbbc_uv_write(fd, data, size); }
int mrbbc_uv_env_set(const char *name, const char *value) { return value != NULL ? uv_os_setenv(name, value) : uv_os_unsetenv(name); }
int mrbbc_uv_syscall(const long *args, int n, long *result) { (void)args; (void)n; (void)result; return UV_ENOSYS; }
int mrbbc_uv_fork(void) { return UV_ENOSYS; }
int mrbbc_uv_can_fork(void) { return 0; }
int mrbbc_uv_exec(const MrbbcUvChildOpts *opts) { (void)opts; return UV_ENOSYS; }
int mrbbc_uv_dup(int fd) { (void)fd; return UV_ENOSYS; }
int mrbbc_uv_dup2(int oldfd, int newfd) { (void)oldfd; (void)newfd; return UV_ENOSYS; }
#endif

#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/un.h>

int mrbbc_uv_resolve(const char *host, char ips[MRBBC_UV_ADDRS][MRBBC_UV_ADDR]) {
  struct addrinfo hints, *list, *a;
  int n = 0;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, NULL, &hints, &list) != 0) return -1;
  for (a = list; a != NULL && n < MRBBC_UV_ADDRS; a = a->ai_next)
    if (getnameinfo(a->ai_addr, a->ai_addrlen, ips[n], MRBBC_UV_ADDR, NULL, 0, NI_NUMERICHOST) == 0) n++;
  freeaddrinfo(list);
  return n;
}

int mrbbc_uv_sock_pipe(int fds[2]) {
  int i;
  if (pipe(fds) != 0) return -errno;
  for (i = 0; i < 2; i++) {
    fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
  }
  return 0;
}

int mrbbc_uv_popen(char **argv, char **env, const int fds[3], int pgroup, const char *cwd) {
  int err_p[2], i, e = 0;
  ssize_t r;
  pid_t child;
  if (pipe(err_p) != 0) return -errno;
  fcntl(err_p[1], F_SETFD, FD_CLOEXEC);
  /* (the child's ends block, as a program expects of its standard streams) */
  for (i = 0; i < 3; i++)
    if (fds[i] >= 0) fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) & ~O_NONBLOCK);
  child = fork();
  if (child == 0) {
    int to[3];
    close(err_p[0]);
    if (pgroup) setpgid(0, 0);
    /* first above the standard streams, so that no dup2 below takes another's descriptor */
    for (i = 0; i < 3; i++) {
      to[i] = fds[i] < 0 ? -1 : fcntl(fds[i], F_DUPFD_CLOEXEC, 3);
      if (fds[i] >= 0 && to[i] < 0) goto fail;
    }
    for (i = 0; i < 3; i++)
      if (to[i] >= 0 && dup2(to[i], i) < 0) goto fail;
    if (cwd != NULL && chdir(cwd) != 0) goto fail;
    for (i = 0; env[i] != NULL; i++) {
      char *eq = strchr(env[i], '=');
      if (eq == NULL) unsetenv(env[i]);
      else putenv(env[i]);
    }
    execvp(argv[0], argv);
  fail:
    e = errno;
    while (write(err_p[1], &e, sizeof e) < 0 && errno == EINTR) {}
    _exit(127);
  }
  e = child < 0 ? errno : 0;
  close(err_p[1]);
  if (child > 0) {
    do r = read(err_p[0], &e, sizeof e);
    while (r < 0 && errno == EINTR);
    if (r <= 0) e = 0;
    else while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
  }
  close(err_p[0]);
  return e != 0 ? -e : (int)child;
}

int mrbbc_uv_kill(int pid, int sig) { return kill(pid, sig) == 0 ? 0 : -errno; }

int mrbbc_uv_waitpid(int pid, int *raw) {
  int r;
  do r = (int)waitpid(pid, raw, WNOHANG);
  while (r < 0 && errno == EINTR);
  return r < 0 ? -errno : r == 0 ? -EAGAIN : 0;
}

int mrbbc_uv_wait(int fd, int writing, double timeout) {
  struct pollfd p;
  int r, ms = timeout < 0 ? -1 : timeout > 2000000 ? 2000000000 : (int)(timeout * 1000 + 0.999);
  p.fd = fd;
  p.events = writing ? POLLOUT : POLLIN;
  do r = poll(&p, 1, ms);
  while (r < 0 && errno == EINTR);
  return r < 0 ? -errno : r > 0;
}

int mrbbc_uv_tcp_connect(const char *ip, int port, double timeout) {
  struct addrinfo hints, *a;
  char service[16];
  int fd, err = 0, r;
  socklen_t len = sizeof err;
  memset(&hints, 0, sizeof hints);
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_NUMERICHOST;
  snprintf(service, sizeof service, "%d", port);
  if (getaddrinfo(ip, service, &hints, &a) != 0) return -EINVAL;
  fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
  if (fd < 0 || fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0)
    err = errno;
  else if (connect(fd, a->ai_addr, a->ai_addrlen) < 0) {
    if (errno != EINPROGRESS) {
      err = errno;
    } else {
      r = mrbbc_uv_wait(fd, 1, timeout);
      if (r <= 0) err = r == 0 ? ETIMEDOUT : -r;
      else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) err = errno;
    }
  }
  freeaddrinfo(a);
  if (err == 0) return fd;
  if (fd >= 0) close(fd);
  return -err;
}

static int sock_own(int fd) { /* a socket as every one here is: non-blocking, closed in a child */
  if (fd < 0) return -errno;
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
  fcntl(fd, F_SETFD, FD_CLOEXEC);
  return fd;
}
static int unix_address(struct sockaddr_un *a, const char *path) {
  memset(a, 0, sizeof *a);
  a->sun_family = AF_UNIX;
  if (strlen(path) >= sizeof a->sun_path) return -ENAMETOOLONG;
  strcpy(a->sun_path, path);
  return 0;
}
int mrbbc_uv_unix_listen(const char *path) {
  struct sockaddr_un a;
  int fd, e = unix_address(&a, path);
  if (e < 0) return e;
  if ((fd = sock_own(socket(AF_UNIX, SOCK_STREAM, 0))) < 0) return fd;
  if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 && listen(fd, SOMAXCONN) == 0) return fd;
  e = -errno;
  close(fd);
  return e;
}
int mrbbc_uv_unix_connect(const char *path, double timeout) {
  struct sockaddr_un a;
  int fd, e = unix_address(&a, path);
  double waited = 0;
  if (e < 0) return e;
  if ((fd = sock_own(socket(AF_UNIX, SOCK_STREAM, 0))) < 0) return fd;
  while (connect(fd, (struct sockaddr *)&a, sizeof a) != 0) {
    /* (a listener whose queue is full is EAGAIN, which nothing tells the end of) */
    if (errno == EINTR) continue;
    if (errno != EAGAIN || (timeout >= 0 && waited >= timeout)) {
      e = errno == EAGAIN ? -ETIMEDOUT : -errno;
      close(fd);
      return e;
    }
    poll(NULL, 0, 5);
    waited += 0.005;
  }
  return fd;
}
int mrbbc_uv_accept(int fd) {
  int r;
  do r = accept(fd, NULL, NULL);
  while (r < 0 && (errno == EINTR || errno == ECONNABORTED));
  if (r < 0 && errno == EWOULDBLOCK) return -EAGAIN;
  return sock_own(r);
}
int mrbbc_uv_socketpair(int fds[2]) {
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) return -errno;
  sock_own(fds[0]);
  sock_own(fds[1]);
  return 0;
}
int mrbbc_uv_shutdown(int fd, int how) { return shutdown(fd, how == 0 ? SHUT_RD : how == 1 ? SHUT_WR : SHUT_RDWR) == 0 ? 0 : -errno; }

long mrbbc_uv_recv(int fd, char *data, long size) {
  ssize_t n;
  do n = recv(fd, data, (size_t)size, 0);
  while (n < 0 && errno == EINTR);
  if (n < 0 && errno == ENOTSOCK) {
    do n = read(fd, data, (size_t)size);
    while (n < 0 && errno == EINTR);
  }
  return n < 0 ? -(errno == EWOULDBLOCK ? EAGAIN : errno) : (long)n;
}

long mrbbc_uv_send(int fd, const char *data, long size) {
  ssize_t n;
#ifdef MSG_NOSIGNAL
  int flags = MSG_NOSIGNAL; /* a closed peer is EPIPE, not a signal */
#else
  int flags = 0;
#endif
  do n = send(fd, data, (size_t)size, flags);
  while (n < 0 && errno == EINTR);
  if (n < 0 && errno == ENOTSOCK) {
    void (*old)(int) = signal(SIGPIPE, SIG_IGN); /* (a closed pipe is EPIPE, not a signal) */
    do n = write(fd, data, (size_t)size);
    while (n < 0 && errno == EINTR);
    if (old != SIG_ERR) {
      const int e = errno;
      signal(SIGPIPE, old);
      errno = e;
    }
  }
  return n < 0 ? -(errno == EWOULDBLOCK ? EAGAIN : errno) : (long)n;
}

int mrbbc_uv_setsockopt(int fd, int level, int option, int value) {
  return setsockopt(fd, level, option, &value, sizeof value) == 0 ? 0 : -errno;
}
