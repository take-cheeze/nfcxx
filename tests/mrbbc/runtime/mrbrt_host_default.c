/* HOST_DEFAULTS: a weak definition of every function of the host layer (mrbrt_uv.h), so a backend for a small host
 * defines only what it has. Link this file with the backend and compile the runtime with MRBBC_HOST_IO=1; a function the
 * backend defines replaces the default. mrbrt_uv.c (libuv) and mrbrt_posix.c define them all and do not need it.
 *
 * What touches the system fails with -ENOSYS (a Ruby Errno::ENOSYS). What is only arithmetic works: the open flags of a
 * File mode, the File:: constants, Errno names. A backend that reads files defines mrbbc_uv_open (or _open_flags),
 * _read, _close, _stat and _test. */
#include "mrbrt_uv.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>

#define HOST_DEFAULT __attribute__((weak))
#define NO (-ENOSYS)

HOST_DEFAULT int mrbbc_uv_open(const char *path, int writing) { (void)path; (void)writing; return NO; }
HOST_DEFAULT int mrbbc_uv_open_at(const char *path, long long offset) { (void)path; (void)offset; return NO; }
HOST_DEFAULT int mrbbc_uv_open_flags(const char *path, int flags, int perm) {
  (void)perm;
  /* File.open's reads come here: a backend with mrbbc_uv_open only still opens */
  return mrbbc_uv_open(path, (flags & O_ACCMODE) != O_RDONLY);
}
HOST_DEFAULT int mrbbc_uv_close(int fd) { (void)fd; return NO; }
HOST_DEFAULT int mrbbc_uv_dup(int fd) { (void)fd; return NO; }
HOST_DEFAULT int mrbbc_uv_dup2(int oldfd, int newfd) { (void)oldfd; (void)newfd; return NO; }
HOST_DEFAULT long mrbbc_uv_read(int fd, char *data, unsigned int size) { (void)fd; (void)data; (void)size; return NO; }
HOST_DEFAULT long mrbbc_uv_write(int fd, const char *data, unsigned int size) { (void)fd; (void)data; (void)size; return NO; }
HOST_DEFAULT int mrbbc_uv_test(const char *path, const char *method) { (void)path; (void)method; return 0; }

HOST_DEFAULT int mrbbc_uv_mode_flags(char kind, int plus) {
  int rw = plus ? O_RDWR : kind == 'r' ? O_RDONLY : O_WRONLY;
  if (kind == 'r') return rw;
  if (kind == 'w') return rw | O_CREAT | O_TRUNC;
  if (kind == 'a') return rw | O_CREAT | O_APPEND;
  return -1;
}
HOST_DEFAULT int mrbbc_uv_flags_access(int flags) {
  int acc = flags & O_ACCMODE;
  return acc == O_RDONLY ? 1 : acc == O_WRONLY ? 2 : 3;
}
HOST_DEFAULT int mrbbc_uv_file_const(const char *name, long *value) {
  static const struct { const char *name; long value; } consts[] = {
      {"RDONLY", O_RDONLY}, {"WRONLY", O_WRONLY}, {"RDWR", O_RDWR}, {"CREAT", O_CREAT}, {"EXCL", O_EXCL},
      {"TRUNC", O_TRUNC}, {"APPEND", O_APPEND},
      {"LOCK_SH", 1}, {"LOCK_EX", 2}, {"LOCK_NB", 4}, {"LOCK_UN", 8}, /* flock(2)'s values: a small host has no header */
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

HOST_DEFAULT int mrbbc_uv_stat(const char *path, int follow, long long *size, int *kind) {
  (void)path; (void)follow; (void)size; (void)kind;
  return NO;
}
HOST_DEFAULT int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6],
                                     long long meta[6]) {
  int result = mrbbc_uv_stat(path, follow, size, kind);
  if (result == 0) {
    memset(times, 0, 6 * sizeof times[0]);
    memset(meta, 0, 6 * sizeof meta[0]);
  }
  return result;
}
HOST_DEFAULT int mrbbc_uv_utime(const char *path, double atime, double mtime) {
  (void)path; (void)atime; (void)mtime;
  return NO;
}
HOST_DEFAULT int mrbbc_uv_unlink(const char *path) { (void)path; return NO; }
HOST_DEFAULT int mrbbc_uv_rmdir(const char *path) { (void)path; return NO; }
HOST_DEFAULT int mrbbc_uv_mkdir(const char *path, int mode) { (void)path; (void)mode; return NO; }
HOST_DEFAULT int mrbbc_uv_rename(const char *from, const char *to) { (void)from; (void)to; return NO; }
HOST_DEFAULT int mrbbc_uv_realpath(const char *path, char **out) { (void)path; (void)out; return NO; }
HOST_DEFAULT int mrbbc_uv_chmod(const char *path, int mode) { (void)path; (void)mode; return NO; }
HOST_DEFAULT int mrbbc_uv_fchmod(int fd, int mode) { (void)fd; (void)mode; return NO; }
HOST_DEFAULT int mrbbc_uv_fsync(int fd) { (void)fd; return 0; }
HOST_DEFAULT int mrbbc_uv_copyfile(const char *from, const char *to) { (void)from; (void)to; return NO; }
HOST_DEFAULT int mrbbc_uv_touch_now(const char *path) { (void)path; return NO; }
HOST_DEFAULT int mrbbc_uv_flock(int fd, int op) { (void)fd; (void)op; return NO; }
HOST_DEFAULT int mrbbc_uv_cwd(char *buf, size_t size) {
  if (size < 2) return -ERANGE;
  strcpy(buf, "/");
  return 0;
}
HOST_DEFAULT long mrbbc_uv_scandir(const char *path, char **names, int **kinds) {
  (void)path; (void)names; (void)kinds;
  return NO;
}
HOST_DEFAULT int mrbbc_uv_fnmatch(const char *pattern, const char *name) { return strcmp(pattern, name) == 0; }

/* no child processes */
HOST_DEFAULT int mrbbc_uv_child_run(const MrbbcUvChildOpts *opts, MrbbcUvCapture *cap, int *pid, int *status) {
  (void)opts; (void)cap; (void)pid; (void)status;
  return NO;
}
HOST_DEFAULT int mrbbc_uv_child_spawn(const MrbbcUvChildOpts *opts, int *pid) { (void)opts; (void)pid; return NO; }
HOST_DEFAULT int mrbbc_uv_child_wait(int pid, int nohang, int *done_pid, int *status) {
  (void)pid; (void)nohang; (void)done_pid; (void)status;
  return -ECHILD;
}
HOST_DEFAULT int mrbbc_uv_popen(char **argv, char **env, const int fds[3], int pgroup, const char *cwd) {
  (void)argv; (void)env; (void)fds; (void)pgroup; (void)cwd;
  return NO;
}
HOST_DEFAULT int mrbbc_uv_waitpid(int pid, int *raw) { (void)pid; (void)raw; return -ECHILD; }
HOST_DEFAULT int mrbbc_uv_kill(int pid, int sig) { (void)pid; (void)sig; return NO; }
HOST_DEFAULT int mrbbc_uv_getpid(void) { return 1; }
HOST_DEFAULT int mrbbc_uv_symlink(const char *from, const char *to) { (void)from; (void)to; return NO; }
HOST_DEFAULT int mrbbc_uv_link(const char *from, const char *to) { (void)from; (void)to; return NO; }
HOST_DEFAULT int mrbbc_uv_writable_dir(const char *path) { (void)path; return 0; }
HOST_DEFAULT int mrbbc_uv_mkdtemp(char *tmpl) { (void)tmpl; return NO; }
HOST_DEFAULT int mrbbc_uv_exec(const MrbbcUvChildOpts *opts) { (void)opts; return NO; }
HOST_DEFAULT int mrbbc_uv_readlink(const char *path, char **out) { (void)path; (void)out; return NO; }
HOST_DEFAULT int mrbbc_uv_fd_flags(int fd) { (void)fd; return NO; }
HOST_DEFAULT int mrbbc_uv_pipe(int fds[2]) { (void)fds; return NO; }
HOST_DEFAULT int mrbbc_uv_sock_pipe(int fds[2]) { (void)fds; return NO; }
HOST_DEFAULT int mrbbc_uv_socketpair(int fds[2]) { (void)fds; return NO; }
HOST_DEFAULT long mrbbc_uv_write_pipe(int fd, const char *data, unsigned int size) { (void)fd; (void)data; (void)size; return NO; }
HOST_DEFAULT int mrbbc_uv_env_set(const char *name, const char *value) { (void)name; (void)value; return NO; }
HOST_DEFAULT int mrbbc_uv_fork(void) { return NO; }
HOST_DEFAULT int mrbbc_uv_can_fork(void) { return 0; }
HOST_DEFAULT int mrbbc_uv_syscall(const long *args, int n, long *result) { (void)args; (void)n; (void)result; return NO; }
/* an empty environment */
HOST_DEFAULT char **mrbbc_uv_env_merge(char *const *names, char *const *values, long n, int clear) {
  (void)names; (void)values; (void)n; (void)clear;
  return calloc(1, sizeof(char *));
}
HOST_DEFAULT void mrbbc_uv_env_free(char **env) { free(env); }
HOST_DEFAULT int mrbbc_uv_needs_shell(const char *cmd) { (void)cmd; return 0; }
HOST_DEFAULT const char *mrbbc_uv_signal_name(int sig) { (void)sig; return "?"; }

HOST_DEFAULT const char *mrbbc_uv_error(int code) { return strerror(-code); }
static const struct { int code; const char *name; } errnos[] = {
    {EPERM, "EPERM"},   {ENOENT, "ENOENT"}, {EIO, "EIO"},         {EBADF, "EBADF"},   {ENOMEM, "ENOMEM"},
    {EACCES, "EACCES"}, {EEXIST, "EEXIST"}, {ENODEV, "ENODEV"},   {ENOTDIR, "ENOTDIR"}, {EISDIR, "EISDIR"},
    {EINVAL, "EINVAL"}, {EMFILE, "EMFILE"}, {ENOSPC, "ENOSPC"},   {EROFS, "EROFS"},   {ENOSYS, "ENOSYS"},
    {ERANGE, "ERANGE"}, {ECHILD, "ECHILD"}, {ENOTEMPTY, "ENOTEMPTY"},
};
HOST_DEFAULT const char *mrbbc_uv_error_name(int code) {
  size_t i;
  for (i = 0; i < sizeof errnos / sizeof errnos[0]; i++)
    if (errnos[i].code == -code) return errnos[i].name;
  return "EIO";
}
HOST_DEFAULT int mrbbc_uv_errno_known(const char *name) {
  size_t i;
  for (i = 0; i < sizeof errnos / sizeof errnos[0]; i++)
    if (strcmp(errnos[i].name, name) == 0) return 1;
  return 0;
}

/* TCP client sockets */
HOST_DEFAULT int mrbbc_uv_resolve(const char *host, char ips[MRBBC_UV_ADDRS][MRBBC_UV_ADDR]) { (void)host; (void)ips; return -1; }
HOST_DEFAULT int mrbbc_uv_tcp_connect(const char *ip, int port, double timeout) { (void)ip; (void)port; (void)timeout; return NO; }
HOST_DEFAULT int mrbbc_uv_unix_listen(const char *path) { (void)path; return NO; }
HOST_DEFAULT int mrbbc_uv_unix_connect(const char *path, double timeout) { (void)path; (void)timeout; return NO; }
HOST_DEFAULT int mrbbc_uv_accept(int fd) { (void)fd; return NO; }
HOST_DEFAULT int mrbbc_uv_shutdown(int fd, int how) { (void)fd; (void)how; return NO; }
HOST_DEFAULT long mrbbc_uv_recv(int fd, char *data, long size) { (void)fd; (void)data; (void)size; return NO; }
HOST_DEFAULT long mrbbc_uv_send(int fd, const char *data, long size) { (void)fd; (void)data; (void)size; return NO; }
HOST_DEFAULT int mrbbc_uv_wait(int fd, int writing, double timeout) { (void)fd; (void)writing; (void)timeout; return NO; }
HOST_DEFAULT int mrbbc_uv_setsockopt(int fd, int level, int option, int value) {
  (void)fd; (void)level; (void)option; (void)value;
  return NO;
}
