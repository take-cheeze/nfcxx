pre(0 <= a && a <= 1000)
pre(0 <= b && b <= 1000)
post(r: r == a + b)
int bounded_add(int a, int b) {
    return a + b;
}

int main() {
    return bounded_add(3, 4) - 7;
}
