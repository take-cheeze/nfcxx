int sum_to(int n) {
    int i = 0;
    int s = 0;
    while (i < n) {
        s = s + i;
        i = i + 1;
    }
    return s;
}

int digit_sum(int n) {
    if (n == 0) {
        return 0;
    }
    return (n % 10) + digit_sum(n / 10);
}
