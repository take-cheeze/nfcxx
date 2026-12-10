/* compiled by the host gcc for dollar_ident.c */
int here$twice(int a);
int from_gcc$sum(int a, int b) { return here$twice(a) / 2 + b; }
