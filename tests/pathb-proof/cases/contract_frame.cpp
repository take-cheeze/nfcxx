void set_to(int* p, int v);
void fill_prefix(int* p, int n);

int use_written() {
    int x = 0;
    set_to(&x, 42);
    return x;
}

int use_untouched() {
    int x = 1;
    int y = 2;
    set_to(&x, 42);
    return y;
}

int keeps_tail() {
    int a[8];
    a[7] = 42;
    fill_prefix(a, 4);
    return a[7];
}

int forgets_prefix() {
    int a[8];
    a[2] = 42;
    fill_prefix(a, 4);
    return a[2];
}
