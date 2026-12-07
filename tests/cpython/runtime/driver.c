/* Runs the lowered module (pyf_0) and prints its global `result` the way the reference prints it with print(): str() of
 * the value (pyrt_print_result). A module that never binds `result` has no value to print. */
#include <stdint.h>
#include <stdio.h>

#include "pyrt.h"

extern PV pyg_result;

int main(void) {
  PV ret = {0, 0, 0, 0};
  PV args[1] = {{0, 0, 0, 0}};
  pyf_0(&ret, args);
  pyrt_print_result(&pyg_result);
  return 0;
}
