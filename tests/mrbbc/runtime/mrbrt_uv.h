/* The host layer: what the runtime needs of the system (MRBBC_HOST_IO, mrbrt.h), implemented by mrbrt_uv.c, mrbrt_posix.c
 * or a backend of the host's own over mrbrt_host_default.c. It uses only bytes, descriptors and error codes (negative errno
 * values); it does not own Ruby values or GC roots. The mrbbc_uv_ names are from the first backend. */
#ifndef MRBBC_MRBRT_UV_H
#define MRBBC_MRBRT_UV_H
#include <stddef.h>
int mrbbc_uv_open(const char *path, int writing);
int mrbbc_uv_open_at(const char *path, long long offset); /* to write there: made if missing, not truncated */
int mrbbc_uv_close(int fd);
int mrbbc_uv_dup(int fd);
int mrbbc_uv_dup2(int oldfd, int newfd);
long mrbbc_uv_read(int fd, char *data, unsigned int size);
long mrbbc_uv_write(int fd, const char *data, unsigned int size);
int mrbbc_uv_test(const char *path, const char *method);
/* the kinds of mrbbc_uv_stat and mrbbc_uv_scandir */
enum { MRBBC_UV_OTHER = 0, MRBBC_UV_FILE = 1, MRBBC_UV_DIR = 2, MRBBC_UV_LINK = 3, MRBBC_UV_UNKNOWN = 4 };
int mrbbc_uv_open_flags(const char *path, int flags, int perm);
int mrbbc_uv_mode_flags(char kind, int plus);
int mrbbc_uv_flags_access(int flags);
int mrbbc_uv_file_const(const char *name, long *value);
int mrbbc_uv_stat(const char *path, int follow, long long *size, int *kind);
int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6], long long meta[6]);
int mrbbc_uv_utime(const char *path, double atime, double mtime);
int mrbbc_uv_unlink(const char *path);
int mrbbc_uv_rmdir(const char *path);
int mrbbc_uv_mkdir(const char *path, int mode);
int mrbbc_uv_rename(const char *from, const char *to);
int mrbbc_uv_realpath(const char *path, char **out);
int mrbbc_uv_chmod(const char *path, int mode);
int mrbbc_uv_fchmod(int fd, int mode);
int mrbbc_uv_fsync(int fd);
int mrbbc_uv_copyfile(const char *from, const char *to);
int mrbbc_uv_touch_now(const char *path);
int mrbbc_uv_flock(int fd, int op);
int mrbbc_uv_cwd(char *buf, size_t size);
long mrbbc_uv_scandir(const char *path, char **names, int **kinds);
int mrbbc_uv_fnmatch(const char *pattern, const char *name);
/* Child processes (Kernel#system, spawn, backticks, Open3.capture*): uv_spawn on the default loop, run until the child
 * exits. A child's standard stream is the host's (MRBBC_UV_INHERIT), a pipe the parent reads into a buffer
 * (MRBBC_UV_CAPTURE; stderr's MRBBC_UV_TO_OUT: the pipe of stdout), or for stdin a pipe fed with in_data. */
enum { MRBBC_UV_INHERIT = 0, MRBBC_UV_CAPTURE = 1, MRBBC_UV_TO_OUT = 2, MRBBC_UV_FEED = 3 };
#define MRBBC_UV_KEEP 16
typedef struct {
  const char *file;  /* the program: searched in PATH when it has no '/' */
  char **args;       /* argv, NULL-terminated */
  char **env;        /* "NAME=value" strings, NULL-terminated, or NULL for the host's environment */
  const char *cwd;   /* or NULL */
  int in_mode, out_mode, err_mode;
  const char *in_data;
  size_t in_len;
  int in_fd;            /* the host descriptor the child's stdin is when it is no pipe (0, or a redirection) */
  int out_fd, err_fd; /* the host descriptor an inherited stdout / stderr is (1 and 2, or a redirection: spawn(..., out: $stderr)) */
  int pgroup;           /* 1: the child has a process group of its own, or the group's number + 1 */
  int close_others;     /* only the kept descriptors past the standard streams stay open */
  int keep_n;           /* spawn(..., 5 => io): keep[k][0] is the child's descriptor, keep[k][1] the host's */
  int keep[MRBBC_UV_KEEP][2];
} MrbbcUvChildOpts;
typedef struct {
  char *out, *err; /* malloc'd (the caller frees), or NULL when nothing was read */
  size_t out_len, err_len;
} MrbbcUvCapture;
int mrbbc_uv_child_run(const MrbbcUvChildOpts *opts, MrbbcUvCapture *cap, int *pid, int *status);
int mrbbc_uv_child_spawn(const MrbbcUvChildOpts *opts, int *pid);
int mrbbc_uv_child_wait(int pid, int nohang, int *done_pid, int *status);
int mrbbc_uv_getpid(void);
int mrbbc_uv_symlink(const char *from, const char *to);
int mrbbc_uv_link(const char *from, const char *to);
int mrbbc_uv_writable_dir(const char *path);   /* 1: a directory files can be made in */
int mrbbc_uv_mkdtemp(char *tmpl);              /* mkdtemp(3): the XXXXXX of tmpl is filled in */
/* this process becomes the command (cwd, out_fd, err_fd, env, file and args of OPTS); returns the error when it cannot */
int mrbbc_uv_exec(const MrbbcUvChildOpts *opts);
int mrbbc_uv_readlink(const char *path, char **out); /* malloc'd: the caller frees */
int mrbbc_uv_fd_flags(int fd);                       /* an open descriptor's open(2) flags, or the error */
int mrbbc_uv_pipe(int fds[2]);                       /* fds[0] reads what fds[1] writes; no child inherits either */
/* write(2) to a pipe whose reader may be gone: -EPIPE, not SIGPIPE's end of the process */
long mrbbc_uv_write_pipe(int fd, const char *data, unsigned int size);
int mrbbc_uv_env_set(const char *name, const char *value); /* this process's environment (VALUE NULL: NAME is removed) */
int mrbbc_uv_fork(void); /* fork(2): the child's pid (mrbbc_uv_child_wait waits for it), 0 in the child */
int mrbbc_uv_can_fork(void); /* 1 where the host has it */
/* syscall(2) of ARGS[0..n) (n <= 7; ARGS[0] is the number): 0 with its result in *RESULT, or the error */
int mrbbc_uv_syscall(const long *args, int n, long *result);
char **mrbbc_uv_env_merge(char *const *names, char *const *values, long n, int clear);
void mrbbc_uv_env_free(char **env);
int mrbbc_uv_needs_shell(const char *cmd);
const char *mrbbc_uv_signal_name(int sig);
const char *mrbbc_uv_error(int code);

/* TCP client sockets (mrbrt.c's mrbbc_sock, closed_world_prelude.rb): POSIX calls, a negative errno on failure. The sockets
 * are non-blocking: recv and send give -EAGAIN when they would wait. timeout is in seconds, negative for none. */
#define MRBBC_UV_ADDRS 16
#define MRBBC_UV_ADDR 64
int mrbbc_uv_resolve(const char *host, char ips[MRBBC_UV_ADDRS][MRBBC_UV_ADDR]); /* the count, or -1 */
int mrbbc_uv_tcp_connect(const char *ip, int port, double timeout);
long mrbbc_uv_recv(int fd, char *data, long size);
long mrbbc_uv_send(int fd, const char *data, long size);
int mrbbc_uv_wait(int fd, int writing, double timeout); /* 1 ready, 0 timed out */
int mrbbc_uv_setsockopt(int fd, int level, int option, int value);
/* Pipes and a child on them (IO.pipe and Open3.popen3 of closed_world_prelude.rb): recv and send above take a pipe too. The
 * child gets fds[0..2] (-1: the parent's own), and is waited for by its pid: poll gives its raw wait status, or -EAGAIN. */
int mrbbc_uv_sock_pipe(int fds[2]);
/* UNIX domain sockets: a listening one, a connection to one, and the next connection of a listening one (-EAGAIN: none yet) */
int mrbbc_uv_unix_listen(const char *path);
int mrbbc_uv_unix_connect(const char *path, double timeout);
int mrbbc_uv_accept(int fd);
int mrbbc_uv_socketpair(int fds[2]);
int mrbbc_uv_shutdown(int fd, int how); /* 0 reading, 1 writing, 2 both */
int mrbbc_uv_popen(char **argv, char **env, const int fds[3], int pgroup, const char *cwd);
int mrbbc_uv_waitpid(int pid, int *raw);
int mrbbc_uv_kill(int pid, int sig);
const char *mrbbc_uv_error_name(int code);
int mrbbc_uv_errno_known(const char *name);
#endif
