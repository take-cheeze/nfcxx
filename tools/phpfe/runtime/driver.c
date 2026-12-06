/* The entry point of a program lowered by the PHP front end (tools/phpfe): runs the file's top-level code (php_main,
 * which declares the classes and functions first) and exits with status 0, as the CLI does when the script ends without
 * exit(). An uncaught exception ends the program from the runtime (status 255). */
#include <stdio.h>

#include "phprt.h"

int main(void) {
  PV ret = {PHP_NULL, 0, 0};
  phprt_init();
  php_main(&ret, NULL, 0, NULL, NULL);
  fflush(stdout);
  return 0;
}
