typedef short v8 __attribute__((vector_size(16)));
int get(v8 *a, int i) { return __builtin_ia32_vec_ext_v8hi(*a, i & 7); }
int main(void) { v8 a = {1, 2, 3, 4, 5, 6, 7, 8}; int s = 0; for (int i = 0; i < 8; i++) s = s * 3 + get(&a, i); return s != 4916; }
