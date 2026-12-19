// std::atomic and __sync on the csky runtime (lib/csky/atomic.c). qemu's user mode cannot run mfcr/psrclr, so the
// lock is replaced by one that checks the calls are paired and not nested.
// EXPECT: 42
#include <atomic>
#include <cstdint>
static int depth, locks, bad;
extern "C" unsigned nfcxx_atomic_lock() { if (depth++) bad = 1; ++locks; return 0x55; }
extern "C" void nfcxx_atomic_unlock(unsigned p) { if (--depth || p != 0x55) bad = 1; }

struct Big { int a, b, c; };
static std::atomic<uint8_t> a1{250};
static std::atomic<uint16_t> a2{65000};
static std::atomic<uint32_t> a4{7};
static std::atomic<uint64_t> a8{1ull << 40};
static std::atomic<Big> ab{Big{1, 2, 3}};
static int legacy = 10;

#define CHECK(x) do { if (!(x)) return __LINE__ % 40; } while (0)

int main() {
    CHECK(a1.fetch_add(10) == 250 && a1.load() == 4);
    CHECK(a2.fetch_sub(1) == 65000 && a2 == 64999);
    CHECK(a4.fetch_or(8) == 7 && a4.fetch_and(~1u) == 15 && a4.fetch_xor(3) == 14 && a4 == 13);
    CHECK(++a4 == 14 && a4-- == 14 && a4 == 13);
    CHECK(a8.fetch_add(5) == (1ull << 40) && a8.load() == (1ull << 40) + 5);
    CHECK(a8.exchange(9) == (1ull << 40) + 5 && a8 == 9);
    uint32_t e = 1;
    CHECK(!a4.compare_exchange_strong(e, 99) && e == 13);
    CHECK(a4.compare_exchange_strong(e, 99) && a4 == 99);
    uint64_t e8 = 9;
    CHECK(a8.compare_exchange_strong(e8, 1ull << 50) && a8 == (1ull << 50));
    Big x = ab.load();
    CHECK(x.a == 1 && x.c == 3);
    CHECK(ab.exchange(Big{4, 5, 6}).b == 2 && ab.load().b == 5);
    Big y{0, 0, 0};
    CHECK(!ab.compare_exchange_strong(y, Big{7, 7, 7}) && y.a == 4);
    CHECK(ab.compare_exchange_strong(y, Big{7, 7, 7}) && ab.load().c == 7);
    CHECK(__sync_fetch_and_add(&legacy, 5) == 10 && __sync_add_and_fetch(&legacy, 1) == 16);
    CHECK(__sync_val_compare_and_swap(&legacy, 16, 20) == 16 && __sync_bool_compare_and_swap(&legacy, 20, 21) && legacy == 21);
    CHECK(__sync_lock_test_and_set(&legacy, 1) == 21 && legacy == 1);
    __sync_synchronize();
    std::atomic_thread_fence(std::memory_order_seq_cst);
    CHECK(!bad && depth == 0 && locks > 20);
    return 42;
}
