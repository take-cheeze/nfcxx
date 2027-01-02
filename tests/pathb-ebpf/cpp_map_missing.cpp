// Index 9 is past the 4 entries of m: the lookup returns NULL and the program returns -1.
extern "C" {
__attribute__((section("maps"), used)) unsigned int m[4];
}
extern "C" void *bpf_map_lookup_elem(void *map, const void *key);

extern "C" int map_prog(void) {
  unsigned int k = 9;
  unsigned int *p = (unsigned int *)bpf_map_lookup_elem((void *)&m, &k);
  return p ? (int)*p : -1;
}
