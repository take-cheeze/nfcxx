/* The libuv boundary uses only bytes, descriptors and error codes; it does not own Ruby values or GC roots. */
#ifndef MRBBC_MRBRT_UV_H
#define MRBBC_MRBRT_UV_H
#include <stddef.h>
int mrbbc_uv_open(const char *path, int writing);
int mrbbc_uv_close(int fd);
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
int mrbbc_uv_stat_times(const char *path, int follow, long long *size, int *kind, long long times[6]);
int mrbbc_uv_utime(const char *path, double atime, double mtime);
int mrbbc_uv_unlink(const char *path);
int mrbbc_uv_rmdir(const char *path);
int mrbbc_uv_mkdir(const char *path, int mode);
int mrbbc_uv_rename(const char *from, const char *to);
int mrbbc_uv_chmod(const char *path, int mode);
int mrbbc_uv_fchmod(int fd, int mode);
int mrbbc_uv_fsync(int fd);
int mrbbc_uv_copyfile(const char *from, const char *to);
int mrbbc_uv_touch_now(const char *path);
int mrbbc_uv_flock(int fd, int op);
int mrbbc_uv_cwd(char *buf, size_t size);
long mrbbc_uv_scandir(const char *path, char **names, int **kinds);
int mrbbc_uv_fnmatch(const char *pattern, const char *name);
const char *mrbbc_uv_error(int code);
const char *mrbbc_uv_error_name(int code);
#endif
