#include <stdint.h>
extern "C" {
void probe_zero(int32_t *acc) { for (int i = 0; i < 32; i++) acc[i] = 0; }
}
