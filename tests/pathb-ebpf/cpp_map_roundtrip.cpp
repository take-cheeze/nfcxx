// An array map m (4 entries of u32). The program stores 42 at index 1 and reads it back: 42.
extern "C" {
__attribute__((section("maps"), used)) unsigned int m[4];
}
extern "C" void *bpf_map_lookup_elem(void *map, const void *key);
extern "C" int bpf_map_update_elem(void *map, const void *key, const void *value, unsigned long long flags);

extern "C" int map_prog(void) {
  unsigned int k = 1, v = 42;
  bpf_map_update_elem((void *)&m, &k, &v, 0);
  unsigned int *p = (unsigned int *)bpf_map_lookup_elem((void *)&m, &k);
  return p ? (int)*p : -1;
}
