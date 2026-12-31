// par_unseq on a processor (scripts/stdpar-build.rb --target=cpu or hexagon): what the host and the device see of each other's
// writes. On a DSP the large allocations have a copy there, which the launches and the host's reads and writes keep up to date;
// a loop that points to other host memory is the host's.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <execution>
#include <fstream>
#include <numeric>
#include <string>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
#include <vector>

#pragma pack(push, 4)
struct Row { int id; const int *p; };   // 12 bytes, the pointer at offset 4
#pragma pack(pop)
struct Node { Node *next; int v; };
struct Base { virtual int f(int x) const { return x + k; } virtual ~Base() {} int k = 1; };
struct Der : Base { int f(int x) const override { return 2 * x + k; } };

int main(int, char **argv) {
  const size_t n = 200000;
  int wrong = 0;
  std::vector<int> a(n), b(n), c(n);
  for (size_t i = 0; i < n; i++) a[i] = (int)i, b[i] = (int)(3 * i);
  const auto par = std::execution::par_unseq;

  // two launches in a row: the second reads what the first wrote, and the host reads the result
  std::transform(par, a.begin(), a.end(), b.begin(), c.begin(), [](int x, int y) { return x + y; });
  std::transform(par, c.begin(), c.end(), c.begin(), [](int x) { return x * 2; });
  for (size_t i = 0; i < n; i += 997) wrong += c[i] != (int)(8 * i);

  // the host writes one element of an input and one of the output between launches
  a[5] = 1000;
  c[7] = -1;
  std::transform(par, a.begin(), a.end(), c.begin(), c.begin(), [](int x, int y) { return x + y; });
  wrong += c[5] != 1000 + 40;
  wrong += c[7] != 7 - 1;
  wrong += c[n - 1] != (int)(9 * (n - 1));
  wrong += b[11] != 33;   // an input that no loop wrote, read after the launches

  // a reduction, twice: its partial results come back each time
  const long long s1 = std::transform_reduce(par, a.begin(), a.end(), 0LL, std::plus<>(), [](int x) { return (long long)x; });
  a[5] = 5;
  const long long s2 = std::reduce(par, a.begin(), a.end(), 0LL);
  wrong += s2 != (long long)n * (n - 1) / 2;
  wrong += s1 != s2 + 995;

  // a body with a pointer to a small array of the host's stack: the same result, wherever it runs
  int weight[4] = {1, 2, 3, 4};
  const int *w = weight;
  std::for_each(par, c.begin(), c.end(), [w](int &x) { x = x * w[2] + w[0]; });
  wrong += c[n - 1] != (int)(9 * (n - 1)) * 3 + 1;

  // pointers kept in device-readable memory: an array of rows
  std::vector<int *> rows(100000);
  for (size_t i = 0; i < rows.size(); i++) rows[i] = &a[i];
  std::vector<int> got(rows.size());
  std::transform(par, rows.begin(), rows.end(), got.begin(), [](const int *p) { return *p + 1; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != (int)i + 1;

  // pointers kept in device-readable memory to small objects of the host, which a DSP has no copy of: the host's loop
  std::vector<int> small[8];
  for (int k = 0; k < 8; k++) small[k].assign(16, 100 * k);
  std::vector<const int *> far(100000);
  for (size_t i = 0; i < far.size(); i++) far[i] = small[i % 8].data() + i % 16;
  std::transform(par, far.begin(), far.end(), got.begin(), [](const int *p) { return *p + 2; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != 100 * (int)(i % 8) + 2;
  // and after the host made them point into device-readable memory again
  for (size_t i = 0; i < far.size(); i++) far[i] = &a[i];
  std::transform(par, far.begin(), far.end(), got.begin(), [](const int *p) { return *p + 3; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != (int)i + 3;

  // a body with unused bytes between its members, which hold whatever was there before
  {
    const float scale = 0.5f;
    const short add = 3;
    const int *ap = a.data();
    float *out = new float[n];
    std::for_each_n(par, out, n, [scale, ap, add, out](float &v) { v = scale * (float)ap[&v - out] + add; });
    for (size_t i = 0; i < n; i += 997) wrong += out[i] != 0.5f * (float)a[i] + 3;
    delete[] out;
  }

  // pointers that are not at a multiple of 8 bytes: to small objects of the host (the host's loop), then into device-readable memory
  {
    std::vector<Row> packed(n);
    std::vector<int> sum(n);
    for (size_t i = 0; i < n; i++) packed[i] = {(int)i, small[i % 8].data() + i % 16};
    std::transform(par, packed.begin(), packed.end(), sum.begin(), [](const Row &r) { return *r.p + r.id; });
    for (size_t i = 0; i < n; i += 997) wrong += sum[i] != 100 * (int)(i % 8) + (int)i;
    for (size_t i = 0; i < n; i++) packed[i].p = &b[i];
    std::transform(par, packed.begin(), packed.end(), sum.begin(), [](const Row &r) { return *r.p + r.id; });
    for (size_t i = 0; i < n; i += 997) wrong += sum[i] != 4 * (int)i;

    // a pointer that the loop makes from a number: the host's loop on a DSP
    std::vector<uintptr_t> number(n);
    for (size_t i = 0; i < n; i++) number[i] = (uintptr_t)(small[i % 8].data() + i % 16);
    std::transform(par, number.begin(), number.end(), sum.begin(), [](uintptr_t x) { return *(const int *)x + 5; });
    for (size_t i = 0; i < n; i += 997) wrong += sum[i] != 100 * (int)(i % 8) + 5;

    // pointers that a loop stored, to memory that the host then fills with pointers to its small objects
    std::vector<Node> from(n), to(n);
    Node *fp = from.data(), *tp = to.data();
    std::for_each(par, from.begin(), from.end(), [fp, tp](Node &x) { x.next = tp + (&x - fp); x.v = 1; });
    Node last[4] = {{nullptr, 7}, {nullptr, 8}, {nullptr, 9}, {nullptr, 10}};
    for (size_t i = 0; i < n; i++) to[i] = {&last[i % 4], (int)i};
    std::transform(par, from.begin(), from.end(), sum.begin(), [](const Node &x) { return x.next->next->v + x.next->v; });
    for (size_t i = 0; i < n; i += 997) wrong += sum[i] != 7 + (int)(i % 4) + (int)i;
  }

  // system calls on memory that a launch left with the device: the C library's, a stream's and the calls themselves
  {
    const std::string path = std::string(argv[0]) + ".bin";
    const size_t bytes = n * sizeof(int);
    std::vector<int> x(n), y(n), z(3 * n);
    for (size_t i = 0; i < n; i++) x[i] = (int)i;
    std::transform(par, x.begin(), x.end(), y.begin(), [](int v) { return v * 3; });
    FILE *f = std::fopen(path.c_str(), "wb");
    wrong += !f || std::fwrite(y.data(), sizeof(int), n, f) != n;
    if (f) std::fclose(f);
    std::transform(par, x.begin(), x.end(), y.begin(), [](int v) { return v * 5; });
    {
      std::ofstream o(path, std::ios::binary | std::ios::app);
      o.write((const char *)y.data(), (std::streamsize)bytes);
      wrong += !o;
    }
    std::transform(par, x.begin(), x.end(), y.begin(), [](int v) { return v * 7; });
    if ((f = std::fopen(path.c_str(), "ab"))) {
      wrong += write(fileno(f), y.data(), bytes) != (ssize_t)bytes;
      std::fclose(f);
    }
    std::fill(par, z.begin(), z.end(), -1);
    if ((f = std::fopen(path.c_str(), "rb"))) {
      wrong += std::fread(z.data(), sizeof(int), n, f) != n;
      wrong += pread(fileno(f), z.data() + 2 * n, bytes, (off_t)(2 * bytes)) != (ssize_t)bytes;
      std::fclose(f);
    }
    {
      std::ifstream in(path, std::ios::binary);
      in.seekg((std::streamoff)bytes);
      in.read((char *)(z.data() + n), (std::streamsize)bytes);
      wrong += !in;
    }
    for (size_t i = 0; i < n; i += 997) wrong += z[i] != (int)i * 3 || z[n + i] != (int)i * 5 || z[2 * n + i] != (int)i * 7;
    std::transform(par, z.begin(), z.begin() + n, y.begin(), [](int v) { return v + 1; });   // the device reads what the calls read
    for (size_t i = 0; i < n; i += 997) wrong += y[i] != (int)i * 3 + 1;
    std::remove(path.c_str());
  }

  // and the calls of sockets, of several buffers at once and for random bytes
  {
    const size_t m = 30000, half = m / 2 * sizeof(int);
    std::vector<int> src(m), dst(m), out(m);
    int *sp = src.data();
    std::for_each(par, src.begin(), src.end(), [sp](int &e) { e = (int)(&e - sp) * 7; });   // the device has the newer ones
    std::fill(par, dst.begin(), dst.end(), -1);
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
      wrong += sendto(sv[0], src.data(), half, 0, nullptr, 0) != (ssize_t)half;
      wrong += recvfrom(sv[1], dst.data(), half, MSG_WAITALL, nullptr, nullptr) != (ssize_t)half;
      struct iovec v = {src.data() + m / 2, half}, r = {dst.data() + m / 2, half};
      struct msghdr mo = {}, mi = {};
      mo.msg_iov = &v, mo.msg_iovlen = 1, mi.msg_iov = &r, mi.msg_iovlen = 1;
      wrong += sendmsg(sv[0], &mo, 0) != (ssize_t)half;
      wrong += recvmsg(sv[1], &mi, MSG_WAITALL) != (ssize_t)half;
      close(sv[0]), close(sv[1]);
    } else {
      wrong++;
    }
    std::transform(par, dst.begin(), dst.end(), out.begin(), [](int v) { return v + 1; });
    for (size_t i = 0; i < m; i += 499) wrong += out[i] != (int)i * 7 + 1;
    const std::string path = std::string(argv[0]) + ".vec";
    const int fd = open(path.c_str(), O_CREAT | O_RDWR | O_TRUNC, 0600);
    struct iovec two[2] = {{out.data(), half}, {out.data() + m / 2, half}}, back[2] = {{dst.data(), half}, {dst.data() + m / 2, half}};
    std::fill(par, dst.begin(), dst.end(), -1);
    wrong += fd < 0 || pwritev(fd, two, 2, 0) != (ssize_t)(2 * half) || preadv(fd, back, 2, 0) != (ssize_t)(2 * half);
    if (fd >= 0) close(fd);
    std::remove(path.c_str());
    wrong += !std::equal(par, dst.begin(), dst.end(), out.begin());
    std::fill(par, dst.begin(), dst.end(), 5);
    wrong += getrandom(dst.data(), 256, 0) != 256;
    wrong += std::count(par, dst.begin() + 64, dst.end(), 5) != (long)(m - 64);
  }

  // calls through pointers to the host's code (a virtual function of a host object, a pointer to a function): on the host
  {
    std::vector<int> a(100000, 3);
    const Base *b = new Der;
    int (*fp)(int) = [](int x) { return x * 5; };
    std::for_each(par, a.begin(), a.end(), [b](int &e) { e = b->f(e); });
    wrong += a[0] != 7 || a[99999] != 7;
    std::for_each(par, a.begin(), a.end(), [fp](int &e) { e = fp(e); });
    wrong += a[0] != 35 || a[99999] != 35;
    delete b;
  }

  // memory that is freed and allocated again
  for (int round = 0; round < 3; round++) {
    std::vector<int16_t> p(70000 + 4096 * round, (int16_t)round), q(p.size());
    std::transform(par, p.begin(), p.end(), q.begin(), [](int16_t x) { return (int16_t)(x + 100); });
    wrong += q[q.size() - 1] != 100 + round;
  }
  std::printf("stdpar mirror: %d wrong\n", wrong);
  return wrong != 0;
}
