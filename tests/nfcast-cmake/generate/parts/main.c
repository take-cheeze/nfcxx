#include <stdio.h>
#include <parts/hdr.h>
#include <gen/made.h>
int obj_c(void);
int main(void) {
  printf("%d\n", obj_c() + HDR + MADE);
  return 0;
}
