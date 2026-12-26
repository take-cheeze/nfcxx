// Template recursion deeper than EDG's default of 64 (snappy's own make_index_sequence), as g++ allows (900).
// EXPECT: 82
template <int N> struct Sum { static constexpr int value = 1 + Sum<N - 1>::value; };
template <> struct Sum<0> { static constexpr int value = 0; };
static_assert(Sum<850>::value == 850);

template <unsigned long... I> struct Seq { static constexpr unsigned long size = sizeof...(I); };
template <unsigned long N, unsigned long... I> struct Make : Make<N - 1, N - 1, I...> {};
template <unsigned long... I> struct Make<0, I...> : Seq<I...> {};

int main() { return (Sum<850>::value + Make<256>::size) % 256; }
