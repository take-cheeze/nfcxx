// A return, break, continue or goto out of a try destroys the objects declared outside it: what such a destructor throws is not for
// the try's catch clauses, and the objects are destroyed once.
// EXPECT: 0
// STDOUT: same
#include <cstdio>
struct D { int k; ~D() noexcept(false) { printf("~D%d\n", k); if (k == 1) throw 7; } };
int brk() { for (int i = 0; i < 2; i++) { D d{1}; try { break; } catch (int) { printf("wrong\n"); } } return 1; }
int cont() { for (int i = 0; i < 1; i++) { D d{1}; try { continue; } catch (int) { printf("wrong\n"); } } return 1; }
int gto() { { D d{1}; try { goto out; } catch (int) { printf("wrong\n"); } } out: return 1; }
int nest() { try { D d{1}; try { try { return 1; } catch (long) {} } catch (int) { printf("wrong\n"); } } catch (int) { printf("right\n"); } return 2; }
int inner() { D o{3}; try { D d{1}; return 1; } catch (int) { printf("right\n"); } return 2; }
int hand() { D d{1}; try { throw 1L; } catch (long) { return 1; } catch (int) { printf("wrong\n"); } return 2; }
int main() { int (*fs[])() = {brk, cont, gto, nest, inner, hand}; for (auto f : fs) { try { printf("%d\n", f()); } catch (int e) { printf("outer %d\n", e); } } return 0; }
