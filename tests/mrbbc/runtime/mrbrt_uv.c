/* Synchronous Ruby operations on libuv. NULL callbacks complete before returning, so no Ruby stack/GC pointer escapes.
 * Every filesystem request is cleaned on success and failure. No event loop or worker callback owns a Ruby value. */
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
#ifndef _WIN32
#include <sys/file.h>
#endif

int mrbbc_uv_open(const char *path, int writing) {
  uv_fs_t req;
  int flags = writing ? O_WRONLY | O_CREAT | O_TRUNC : O_RDONLY;
  int result = uv_fs_open(NULL, &req, path, flags, 0666, NULL);
  uv_fs_req_cleanup(&req);
  return result;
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
  if (strcmp(method, "executable?") == 0 || strcmp(method, "readable?") == 0) {
    result = uv_fs_access(NULL, &req, path, strcmp(method, "readable?") == 0 ? 4 /* R_OK */ : 1 /* X_OK */, NULL);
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
int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6]) {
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

/* copy a file's bytes (FileUtils.cp), the destination created or truncated */
int mrbbc_uv_copyfile(const char *from, const char *to) {
  uv_fs_t req;
  int result = uv_fs_copyfile(NULL, &req, from, to, 0, NULL);
  uv_fs_req_cleanup(&req);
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

const char *mrbbc_uv_error(int code) { return uv_strerror(code); }
const char *mrbbc_uv_error_name(int code) { return uv_err_name(code); }
