/* Experiment (docs/notes/pathb-fork-server.md): a fork server after the preincluded headers, in the manner of clangwerk.

   Included by lexical.c (scripts/setup-pathb.sh). With NFCXX_FORK_SERVER set, the front end compiles the --preinclude files
   and stops where the last of them ends, before a line of the primary source is read. There it serves requests: for each it
   forks, and the child takes the requested file for its primary source and carries on as a plain compilation would.

   The primary source on the command line is a stand-in that is never read. Requests come on stdin, fields ended by NUL and
   a request ended by an empty field: SOURCE, STDOUT-FILE, STDERR-FILE, then any NAME=VALUE for the child's environment.
   "ready\n" is written to stdout when the server is up and "done N\n" (N: the exit status, 128+signal) after each request.
   Requests run one at a time. End of input ends the server. */

/* One NUL-ended field from stdin, unbuffered (no stdio state for a child to inherit); 0: end of input. */
static int nfcxx_fork_field(char *to, size_t size)
{
  size_t n = 0;
  for (;;) {
    char c;
    ssize_t got = read(0, &c, 1);
    if (got < 0 && errno == EINTR) continue;
    if (got != 1) return 0;
    if (n == size) { fputs("nfcxx: fork server: request field too long\n", stderr); _exit(4); }
    to[n++] = c;
    if (c == '\0') return 1;
  }
}

/* The child: give the front end the source `name` in place of the stand-in it opened. */
static void nfcxx_fork_retarget(a_const_char *name)
{
  an_open_file_result	result;
  a_unicode_source_kind	kind;
  a_source_file_ptr	sfp = il_header.primary_source_file;
  char			*copy, *dir;
  FILE			*f;

  f = open_source_file(name, &result, &kind);
  if (f == NULL) { fprintf(stderr, "nfcxx: fork server: cannot open %s\n", name); _exit(2); }
  /* The stand-in stays open: closing it would move the file offset the server shares. */
  copy = strcpy(alloc_primary_file_scope_il((sizeof_t)(strlen(name) + 1)), name);
  curr_ise->file = f;
  curr_input_stream = f;
#if UNICODE_SOURCE_SUPPORTED
  curr_ise->unicode_source_kind = kind;
  curr_file_unicode_source_kind = kind;
  clear_getc_source_state(&curr_file_getc_source_state, kind);
  if (kind != usk_none) multibyte_chars_in_source_enabled = TRUE;
#endif /* UNICODE_SOURCE_SUPPORTED */
  dir = gs_directory_of(copy);
  dir = strcpy((char *)alloc_general((sizeof_t)(strlen(dir) + 1)), dir);
  curr_ise->file_name = copy;
  curr_ise->full_name = copy;
  curr_ise->dir_name = dir;
  sfp->file_name = copy;
  sfp->full_name = copy;
  sfp->name_as_written = copy;
  primary_source_file_name = copy;
  trans_unit_file_name = copy;
  dir_name_of_primary_source_file = dir;
  if (put_dir_of_each_opened_source_file_on_incl_search_path) change_primary_include_search_dir(dir);
}

static void nfcxx_fork_point(void)
{
  STATIC_THREAD int served = 0;
  static char src[8192], out[8192], err[8192], var[65536];
  const char *on = getenv("NFCXX_FORK_SERVER");

  if (served || on == NULL || *on == '\0' || !is_primary_translation_unit) return;
  served = 1;
  fflush(NULL);
  if (write(1, "ready\n", 6) != 6) _exit(4);
  for (;;) {
    pid_t pid;
    int status = 0, n;
    char reply[32];
    if (!nfcxx_fork_field(src, sizeof src) || !nfcxx_fork_field(out, sizeof out) || !nfcxx_fork_field(err, sizeof err)) _exit(0);
    pid = fork();
    if (pid < 0) { perror("nfcxx: fork server: fork"); _exit(4); }
    if (pid == 0) {
      int o = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0666), e = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0666), in;
      if (o < 0 || e < 0 || dup2(o, 1) < 0 || dup2(e, 2) < 0) _exit(2);
      close(o);
      close(e);
      for (;;) {
        char *eq;
        if (!nfcxx_fork_field(var, sizeof var)) _exit(2);
        if (var[0] == '\0') break;
        if ((eq = strchr(var, '=')) == NULL) continue;
        *eq = '\0';
        setenv(var, eq + 1, 1);
      }
      in = open("/dev/null", O_RDONLY);
      if (in > 0) { dup2(in, 0); close(in); }
      nfcxx_fork_retarget(src);
      return;   /* to pop_input_stack: the lexer reads the new file's first line */
    }
    /* the server: the child has read the rest of the request from the shared pipe by the time it exits */
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    n = snprintf(reply, sizeof reply, "done %d\n", WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status));
    if (write(1, reply, (size_t)n) != n) _exit(4);
  }
}
