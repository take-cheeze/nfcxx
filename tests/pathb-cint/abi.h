typedef _Complex int ci; typedef _Complex long cl; typedef _Complex unsigned char cuc; typedef _Complex short cs; typedef _Complex signed char cc;
struct S { ci a; cuc b; }; struct L { cl a; int k; };
ci f1(ci a, int b, cl c, double d, cuc e, cs f, cl g, ci h, cl i, cuc j); cl f2(cl a, cc b); cuc f3(cuc a); cs f4(cs a, struct S s); struct S f5(struct S s, ci k); struct L f6(struct L l); ci fv(int n, ...); cc f7(cc a, cc b);
