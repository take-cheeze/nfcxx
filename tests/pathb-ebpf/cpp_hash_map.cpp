// A hash map h (8 entries, u32 keys and values, section "maps.hash"). The program inserts 7 -> 99, reads it back,
// deletes it, and checks that the lookup is then NULL: 1 when all three hold.
extern "C" {
__attribute__((section("maps.hash"), used)) unsigned int h[8];
}
extern "C" void *bpf_map_lookup_elem(void *map, const void *key);
extern "C" int bpf_map_update_elem(void *map, const void *key, const void *value, unsigned long long flags);
extern "C" int bpf_map_delete_elem(void *map, const void *key);

extern "C" int map_prog(void) {
  unsigned int k = 7, v = 99;
  bpf_map_update_elem((void *)&h, &k, &v, 0);
  unsigned int *p = (unsigned int *)bpf_map_lookup_elem((void *)&h, &k);
  int found = p && *p == 99;
  bpf_map_delete_elem((void *)&h, &k);
  unsigned int *q = (unsigned int *)bpf_map_lookup_elem((void *)&h, &k);
  return (found && q == 0) ? 1 : 0;
}
