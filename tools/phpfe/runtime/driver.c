/* The entry point of a program lowered by the PHP front end (tools/phpfe): registers the compiled files
 * (phprt_files_init, written by scripts/php-build.sh) after the classes written in PHP (runtime/spl.php,
 * runtime/reflection.php, runtime/date.php), fills the CLI's global variables, runs the entry file
 * (phprt_entry) and exits with status 0, as the CLI does when the script ends without exit(). An uncaught exception
 * ends the program from the runtime (status 255). */
#include <stdio.h>

#include "phprt.h"

extern void phprt_files_init(void);
extern const char phprt_entry[];
extern void php_file_spl(PV *, PV *, int, PObj *, PClass *);
extern void php_file_reflection(PV *, PV *, int, PObj *, PClass *);
extern void php_file_date(PV *, PV *, int, PObj *, PClass *);
extern void php_file_dom(PV *, PV *, int, PObj *, PClass *);
extern void php_file_random(PV *, PV *, int, PObj *, PClass *);

int main(int argc, char **argv) {
  phprt_init();
  phprt_run_prelude(php_file_spl);
  phprt_run_prelude(php_file_reflection);
  phprt_run_prelude(php_file_date);
  phprt_run_prelude(php_file_dom);
  phprt_run_prelude(php_file_random);
  phprt_files_init();
  phprt_init_globals(argc, argv, argv[0]);
  phprt_run_main(phprt_entry);
  phprt_shutdown();
  fflush(stdout);
  return 0;
}
