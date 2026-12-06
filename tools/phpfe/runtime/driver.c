/* The entry point of a program lowered by the PHP front end (tools/phpfe): registers the compiled files
 * (phprt_files_init, written by scripts/php-build.sh), fills the CLI's global variables, runs the entry file
 * (phprt_entry) and exits with status 0, as the CLI does when the script ends without exit(). An uncaught exception
 * ends the program from the runtime (status 255). */
#include <stdio.h>

#include "phprt.h"

extern void phprt_files_init(void);
extern const char phprt_entry[];

int main(int argc, char **argv) {
  phprt_init();
  phprt_files_init();
  phprt_init_globals(argc, argv, argv[0]);
  phprt_run_main(phprt_entry);
  phprt_shutdown();
  fflush(stdout);
  return 0;
}
