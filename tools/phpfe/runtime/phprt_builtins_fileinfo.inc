/* Fileinfo uses the host's libmagic database. */
#include <magic.h>

static int fileinfo_builtin(PV *r, PV *args, int nargs) {
  const char *op = to_str(deref(&args[0]))->s;
  if (nargs < 2) fatalf("ArgumentCountError", "__phprt_fileinfo(): Missing handle or flags");
  if (!strcmp(op, "open")) {
    const PV *file = nargs > 2 ? deref(&args[2]) : NULL;
    PStr *path = file && file->tag != PHP_NULL ? to_str(file) : NULL;
    if (path && memchr(path->s, '\0', path->len))
      fatalf("ValueError", "Fileinfo magic database path must not contain null bytes");
    magic_t db = magic_open((int)get_long(deref(&args[1])) | MAGIC_ERROR | MAGIC_SYMLINK);
    if (!db || magic_load(db, path && path->len ? path->s : NULL)) {
      warnf("finfo_open(): %s", db ? magic_error(db) : "Failed to initialize magic database");
      if (db) magic_close(db);
      set_bool(r, 0);
    } else phprt_new_res(r, NULL, db)->type = "fileinfo";
    return 1;
  }
  const PV *handle = deref(&args[1]);
  if (handle->tag != PHP_RESOURCE || strcmp(res_of(handle)->type, "fileinfo") || !res_of(handle)->dir)
    fatalf("Error", "Fileinfo object is not initialized");
  PRes *resource = res_of(handle);
  magic_t db = resource->dir;
  if (!strcmp(op, "release")) {
    magic_close(db);
    resource->dir = NULL;
    set_null(r);
    return 1;
  }
  if (nargs < 3) fatalf("ArgumentCountError", "__phprt_fileinfo(): Missing data or flags");
  if (!strcmp(op, "flags")) {
    set_bool(r, magic_setflags(db, (int)get_long(deref(&args[2])) | MAGIC_ERROR | MAGIC_SYMLINK) == 0);
    return 1;
  }
  int file = !strcmp(op, "file");
  if (!file && strcmp(op, "buffer")) fatalf("Error", "__phprt_fileinfo(): Unknown operation %s", op);
  PStr *input = to_str(deref(&args[2]));
  const char *path = input->s;
  if (file) {
    if (!input->len || memchr(path, '\0', input->len))
      fatalf("ValueError", "finfo_file(): Filename must be a non-empty path without null bytes");
    if (!strncmp(path, "file://", 7)) path += 7;
    else if (strstr(path, "://")) {
      warnf("finfo_file(): Unsupported stream wrapper");
      set_bool(r, 0);
      return 1;
    }
  }
  int flags = nargs > 3 ? (int)get_long(deref(&args[3])) : 0;
  int previous = magic_getflags(db);
  if (flags && magic_setflags(db, flags | MAGIC_ERROR | MAGIC_SYMLINK)) {
    warnf("finfo_%s(): Invalid flags", op);
    set_bool(r, 0);
    return 1;
  }
  const char *value = file ? magic_file(db, phprt_fs(path)) : magic_buffer(db, input->s, input->len);
  PStr *result = value ? cstr(value) : NULL;
  PStr *error = !value && magic_error(db) ? cstr(magic_error(db)) : NULL;
  if (flags) magic_setflags(db, previous);
  if (result) set_pstr(r, result);
  else {
    warnf("finfo_%s(): %s", op, error ? error->s : "Fileinfo detection failed");
    set_bool(r, 0);
  }
  return 1;
}
