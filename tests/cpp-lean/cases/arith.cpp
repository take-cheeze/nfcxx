int sum_to(int n) {
  int s = 0;
  for (int i = 1; i <= n; ++i) {
    if (i == 3) continue;
    if (i > 100) break;
    s += i;
  }
  return s;
}

unsigned gcd(unsigned a, unsigned b) {
  while (b != 0) {
    unsigned t = a % b;
    a = b;
    b = t;
  }
  return a;
}

long long pick(int a, unsigned char c, bool f) {
  long long r = f ? a : c;
  do {
    r = r - 1;
  } while (r > 10 && f);
  switch (a) {
    case 1:
      r = 5;
      break;
    case 2:
      r++;
    case 3:
      r *= 3;
      break;
    default:
      r += 7;
  }
  return r << 1u;
}

bool both(int a, int b) { return a > 0 && (b / a > 1 || !(b % a)); }

unsigned bits(unsigned x, int y) {
  unsigned r = ~x ^ (x << 3) | (x >> 5);
  r += static_cast<unsigned char>(y);
  r -= static_cast<unsigned short>(y * 3);
  r *= 2654435761u;
  return r & 0xffff0fffu;
}

long shifts(int x, long y) { return (x >> 2) + (y << 4) + static_cast<signed char>(x); }

static void bump(int &x, int by) { x += by; }
static void swap(int &x, int &y) {
  int t = x;
  x = y;
  y = t;
}
int twice(int v) {
  int y = v;
  bump(y, 2);
  bump(y, 2);
  return y;
}
int order(int a, int b) {
  if (a > b) swap(a, b);
  int &low = a;
  int &high = b;
  low -= 1;
  high += 1;
  return a * 1000 + b;
}

int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
