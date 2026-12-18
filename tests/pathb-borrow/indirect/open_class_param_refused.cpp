// EXIT: 3
// DIAG: refused: contracted calls require direct function symbols
// An open class: another translation unit may derive from it, and its override has no summary here.
struct Widget {
  virtual int draw(int n) { return n; }
  virtual ~Widget() {}
};
int paint(Widget *w) { return w->draw(2); }
[[nfcxx::unchecked]] int main() {
  Widget w;
  return paint(&w) == 2 ? 0 : 1;
}
