int midpoint_naive(int lo, int hi) {
    return (lo + hi) / 2;
}

int midpoint_safe(int lo, int hi) {
    return lo + (hi - lo) / 2;
}

int shift_left(int x, int n) {
    return x << n;
}
