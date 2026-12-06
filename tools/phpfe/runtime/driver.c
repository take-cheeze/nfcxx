/* The entry point of a program lowered by the PHP front end (tools/phpfe): runs the file's top-level code (php_main) and
 * exits with status 0, as the CLI does when the script ends without exit(). */
#include <stdio.h>

#include "phprt.h"

int main(void) {
  PV ret = {PHP_NULL, 0, 0};
  php_main(&ret);
  fflush(stdout);
  return 0;
}
