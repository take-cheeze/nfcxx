/* tests/profile-ir/mt.c's plugin, opened with dlopen and closed before exit */
int plug_twice(int x) {
  return 2 * x;
}
