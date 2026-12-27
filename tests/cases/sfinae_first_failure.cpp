// PATHB-ONLY: where a substitution stops
// EXPECT: 0
// The substitution of a function type stops at its first failure (CWG 1227): the trailing return type here would be an error outside the
// immediate context (asio's post). And naming a variable template specialization whose type is ill-formed is a failure of the
// substitution, not an error (range-v3's concepts::requires_).
template <class T> struct hard { typedef typename T::nope type; };
template <class T> using hard_t = typename hard<T>::type;
template <bool B, class T = int> struct en {};
template <class T> struct en<true, T> { typedef T type; };
template <bool B> using con = typename en<B>::type;
template <class T> struct has { static const bool value = false; };
template <class R, class T> int init(T &&) { return 1; }
template <class T> auto post(T &&t, con<has<T>::value> = 0) -> decltype(init<void(hard_t<T>)>(t)) { return {}; }
template <class T> int post(const T &, long = 1, long = 2) { return 7; }

template <class A, class B> constexpr bool same = false;
template <class A> constexpr bool same<A, A> = true;
template <bool B> constexpr con<B> requires_ = 0;
template <class I> auto incrementable(I i) -> decltype(requires_<same<I, decltype(i++)>>, char()) { return 1; }
int incrementable(...) { return 0; }
struct weak { void operator++(int) {} };

int main() { return post(1) == 7 && incrementable(1) && !incrementable(weak()) ? 0 : 1; }
