int shadow(int a) {
  int x = a;
  {
    int x = 100;
    x += a;
  }
  for (int x = 0; x < 3; ++x) a += x;
  return x * 1000 + a;
}

int inner(int a) {
  int s = 0;
  if (a > 0) {
    int t = 1;
    s += t;
  } else {
    int t = 2;
    s += t;
  }
  return s;
}

int nest(int n) {
  int s = 0;
  for (int i = 0; i < n; i++) {
    switch (i % 4) {
      case 0:
        continue;
      case 1:
        break;
      default:
        for (int j = 0; j < i; j++) {
          if (j == 2) break;
          if (j == 0) continue;
          s += 10;
        }
    }
    s += 1;
  }
  return s;
}

int alias(int v) {
  int x = v;
  int &r = x;
  const int &c = x;
  r += 3;
  int &q = r;
  q *= 2;
  return x + c;
}

bool truth(int a, long b) {
  bool p = a;
  bool q = static_cast<bool>(b);
  return p != q && !(p && q);
}

static int read(const int &v) { return v + 1; }
int through(int a) { return read(a) + read(7); }

static void count(int n, int &acc) {
  if (n == 0) return;
  acc += n;
  count(n - 1, acc);
}
int total(int n) {
  int acc = 0;
  count(n, acc);
  return acc;
}

int side(int a) {
  int i = a;
  int u = i++;
  int w = ++i;
  int z = (i = 9, i + 1);
  return u * 1000000 + w * 10000 + z * 100 + i;
}

long big(long a, unsigned long b) {
  unsigned long u = static_cast<unsigned long>(a) + b;
  return static_cast<long>(u >> 3) - static_cast<int>(u);
}
