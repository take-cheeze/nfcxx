// Conversions whose operand is a const parameter itself (protobuf's sort with std::greater<int> over floats).
#define NOINLINE __attribute__((noinline))
NOINLINE int f_i(const float x) { return (int)x; }
NOINLINE unsigned f_u(const float x) { return (unsigned)x; }
NOINLINE long f_l(const float x) { return (long)x; }
NOINLINE unsigned long f_ul(const float x) { return (unsigned long)x; }
NOINLINE short f_s(const float x) { return (short)x; }
NOINLINE int d_i(const double x) { return (int)x; }
NOINLINE int vf_i(const volatile float x) { return (int)x; }
NOINLINE double f_d(const float x) { return x; }
NOINLINE float d_f(const double x) { return (float)x; }
NOINLINE float i_f(const int x) { return x; }
NOINLINE double u_d(const unsigned x) { return x; }
NOINLINE float ul_f(const unsigned long x) { return x; }
int main() {
  if (f_i(-7.9f) != -7 || f_u(3e9f) != 3000000000u || f_l(-5e9f) != -5000000000l || f_ul(1e19f) != 9999999980506447872ul || f_s(-300.5f) != -300) return 1;
  if (d_i(-7.9) != -7 || vf_i(8.9f) != 8 || f_d(0.5f) != 0.5 || d_f(0.1) != 0.1f) return 2;
  return i_f(-3) == -3.0f && u_d(4000000000u) == 4e9 && ul_f(1ul << 63) == 9223372036854775808.0f ? 0 : 3;
}
