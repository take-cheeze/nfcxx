// PATHB-ONLY: a reference bound to a part of another local reference in C++26
// EXPECT: 0
// NFCXX-FLAGS: -std=c++26
// A reference bound to a part of what another local reference refers to, `V &s = p.s;`: C++26 made it a constant of the address of p itself
struct V { long a, b; };
struct D { long n; V s; int arr[3]; };
__attribute__((noinline)) D &get(D &d) { return d; }
int one() { D d{1, {2, 3}, {4, 5, 6}}; D &p = get(d); V &s = p.s; return s.b; }                    // 3
int two() { D d{1, {2, 3}, {4, 5, 6}}; D &&p = static_cast<D &&>(get(d)); long &s = p.s.b; return s; }   // 3
int three() { D d{1, {2, 3}, {4, 5, 6}}; D &p = get(d); int &s = p.arr[1]; int *q = &p.arr[2]; int (&t)[3] = p.arr; return s + *q + t[0]; }   // 15
int four(D &p) { V &s = p.s; D &q = p; const V &u = q.s; return s.a + u.b; }                       // 5
int five() { D d{1, {2, 3}, {4, 5, 6}}; D &p = d; V &s = p.s; static D e{1, {2, 7}, {}}; D &g = e; V &h = g.s; return s.b + h.b; }  // 10
int main() { D d{1, {2, 3}, {4, 5, 6}}; int r[5] = {one(), two(), three(), four(d), five()}; int w[5] = {3, 3, 15, 5, 10}; int bad = 0; for (int i = 0; i < 5; i++) if (r[i] != w[i]) bad |= 1 << i; return bad; }
