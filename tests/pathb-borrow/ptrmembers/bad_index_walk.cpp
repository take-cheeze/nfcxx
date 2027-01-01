// The method moves the member itself (`*p++`): a member the summary reaches may not be rebound, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Reader {
  const unsigned char *p;
  const unsigned char *end;
  unsigned char byte() { return p < end ? *p++ : 0; }
};
int main() {
  unsigned char buf[4] = {1, 2, 3, 4};
  Reader r{buf, buf + 4};
  return r.byte();
}
