// EXIT: 3
// DIAG: refused: local access is outside its storage range
#include <stdio.h>
int main() {
  char line[8];
  FILE *f = fopen("x", "r");
  fgets(line, 16, f);
  return line[0];
}
