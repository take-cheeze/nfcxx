// The algorithms for std::execution::par_unseq, included once for each way the policy can be passed (NFCXX_PAR_UNSEQ is the
// parameter's type). With one of them missing, the library's overload for any policy would take that call to the host's threads.
namespace std {

template <class It, class F>
void for_each(NFCXX_PAR_UNSEQ , It first, It last, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(last - first));
  else
    std::for_each(first, last, f);
}

template <class It, class Size, class F>
It for_each_n(NFCXX_PAR_UNSEQ , It first, Size n, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::for_each_n(first, n, f);
  }
}

template <class It, class Out, class Op>
Out transform(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
#ifdef __NFCXX_STDPAR_CPU__
    if constexpr (is_same_v<It, Out>)
      if (first == out) {
        nfcxx_stdpar::launch(nfcxx_stdpar::map_self_body<Out, Op>{out, op}, n);
        return out + n;
      }
#endif
    nfcxx_stdpar::launch(nfcxx_stdpar::map_body<It, Out, Op>{first, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, out, op);
  }
}

template <class It1, class It2, class Out, class Op>
Out transform(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
#ifdef __NFCXX_STDPAR_CPU__
    if constexpr (is_same_v<It2, Out>)
      if (second == out && !nfcxx_stdpar::same_iterator(first, out)) {
        nfcxx_stdpar::launch(nfcxx_stdpar::zip_self_body<It1, Out, Op, false>{first, out, op}, n);
        return out + n;
      }
    if constexpr (is_same_v<It1, Out>)
      if (first == out && !nfcxx_stdpar::same_iterator(second, out)) {
        nfcxx_stdpar::launch(nfcxx_stdpar::zip_self_body<It2, Out, Op, true>{second, out, op}, n);
        return out + n;
      }
#endif
    nfcxx_stdpar::launch(nfcxx_stdpar::zip_body<It1, It2, Out, Op>{first, second, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, second, out, op);
  }
}

template <class It, class T>
void fill(NFCXX_PAR_UNSEQ , It first, It last, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(last - first));
  else
    std::fill(first, last, value);
}

template <class It, class Size, class T>
It fill_n(NFCXX_PAR_UNSEQ , It first, Size n, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::fill_n(first, n, value);
  }
}

template <class It, class Out>
Out copy(NFCXX_PAR_UNSEQ , It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::copy_body<It, Out>{first, out}, n);
    return out + n;
  } else {
    return std::copy(first, last, out);
  }
}

template <class It, class T, class R, class U>
T transform_reduce(NFCXX_PAR_UNSEQ , It first, It last, T init, R reduce_op, U unary) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init, nfcxx_stdpar::get_one<It, U>{first, unary}, reduce_op);
  else
    return std::transform_reduce(first, last, init, reduce_op, unary);
}

template <class It1, class It2, class T, class R, class B>
T transform_reduce(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, T init, R reduce_op, B binary) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init,
                                        nfcxx_stdpar::get_two<It1, It2, B>{first, second, binary}, reduce_op);
  else
    return std::transform_reduce(first, last, second, init, reduce_op, binary);
}

template <class It1, class It2, class T>
T transform_reduce(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, T init) {
  return std::transform_reduce(p, first, last, second, init, plus<>(), multiplies<>());
}

template <class It, class T, class Op>
T reduce(NFCXX_PAR_UNSEQ p, It first, It last, T init, Op op) {
  return std::transform_reduce(p, first, last, init, op, nfcxx_stdpar::same{});
}
template <class It, class T>
T reduce(NFCXX_PAR_UNSEQ p, It first, It last, T init) {
  return std::reduce(p, first, last, init, plus<>());
}
template <class It>
typename iterator_traits<It>::value_type reduce(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::reduce(p, first, last, typename iterator_traits<It>::value_type{}, plus<>());
}

// ---- counts and searches: reductions ----
template <class It, class P>
typename iterator_traits<It>::difference_type count_if(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    return static_cast<typename iterator_traits<It>::difference_type>(nfcxx_stdpar::reduce_indices(
        static_cast<size_t>(last - first), ptrdiff_t(0), nfcxx_stdpar::count_get<It, P>{first, pred}, plus<ptrdiff_t>()));
  else
    return std::count_if(first, last, pred);
}
template <class It, class T>
typename iterator_traits<It>::difference_type count(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  return std::count_if(p, first, last, nfcxx_stdpar::equals<T>{value});
}
template <class It, class P>
It find_if(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    return first + nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::where_get<It, P>{first, pred, n}, nfcxx_stdpar::least{});
  } else {
    return std::find_if(first, last, pred);
  }
}
template <class It, class P>
It find_if_not(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, nfcxx_stdpar::negate<P>{pred});
}
template <class It, class T>
It find(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  return std::find_if(p, first, last, nfcxx_stdpar::equals<T>{value});
}
template <class It, class P>
bool any_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, pred) != last;
}
template <class It, class P>
bool none_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, pred) == last;
}
template <class It, class P>
bool all_of(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, first, last, nfcxx_stdpar::negate<P>{pred}) == last;
}
template <class It1, class It2, class P>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first);
    const size_t at = nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::differ_get<It1, It2, P>{first, second, pred, n}, nfcxx_stdpar::least{});
    return {first + at, second + at};
  } else {
    return std::mismatch(first, last, second, pred);
  }
}
template <class It1, class It2>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second) {
  return std::mismatch(p, first, last, second, equal_to<>());
}
template <class It1, class It2, class P>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, P pred) {
  return std::mismatch(p, first, last, second, pred).first == last;
}
template <class It1, class It2>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second) {
  return std::mismatch(p, first, last, second, equal_to<>()).first == last;
}
template <class It, class C>
It is_sorted_until(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 2) return last;
    return first + nfcxx_stdpar::reduce_indices(n - 1, n, nfcxx_stdpar::unsorted_get<It, C>{first, comp, n}, nfcxx_stdpar::least{});
  } else {
    return std::is_sorted_until(first, last, comp);
  }
}
template <class It>
It is_sorted_until(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_sorted_until(p, first, last, less<>());
}
template <class It, class C>
bool is_sorted(NFCXX_PAR_UNSEQ p, It first, It last, C comp) {
  return std::is_sorted_until(p, first, last, comp) == last;
}
template <class It>
bool is_sorted(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_sorted_until(p, first, last, less<>()) == last;
}
template <class It, class C>
It min_element(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n == 0) return last;
    return first + nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_op<It, C, false>{first, comp});
  } else {
    return std::min_element(first, last, comp);
  }
}
template <class It>
It min_element(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::min_element(p, first, last, less<>());
}
template <class It, class C>
It max_element(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n == 0) return last;
    return first + nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_op<It, C, true>{first, comp});
  } else {
    return std::max_element(first, last, comp);
  }
}
template <class It>
It max_element(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::max_element(p, first, last, less<>());
}

template <class It, class C>
pair<It, It> minmax_element(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n == 0) return {last, last};
    const size_t lo = nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_op<It, C, false>{first, comp});
    const size_t hi = nfcxx_stdpar::reduce_indices(n, size_t(0), nfcxx_stdpar::index_get{}, nfcxx_stdpar::extreme_last_op<It, C, true>{first, comp});
    return {first + lo, first + hi};
  } else {
    return std::minmax_element(first, last, comp);
  }
}
template <class It>
pair<It, It> minmax_element(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::minmax_element(p, first, last, less<>());
}
template <class It, class P>
It adjacent_find(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 2) return last;
    return first + nfcxx_stdpar::reduce_indices(n - 1, n, nfcxx_stdpar::adjacent_get<It, P>{first, pred, n}, nfcxx_stdpar::least{});
  } else {
    return std::adjacent_find(first, last, pred);
  }
}
template <class It>
It adjacent_find(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::adjacent_find(p, first, last, equal_to<>());
}
template <class It1, class It2, class P>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const auto n = std::min<ptrdiff_t>(last - first, last2 - second);
    return std::mismatch(p, first, first + n, second, pred);
  } else {
    return std::mismatch(first, last, second, last2, pred);
  }
}
template <class It1, class It2>
pair<It1, It2> mismatch(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2) {
  return std::mismatch(p, first, last, second, last2, equal_to<>());
}
template <class It1, class It2, class P>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>)
    return last - first == last2 - second && std::mismatch(p, first, last, second, pred).first == last;
  else
    return std::equal(first, last, second, last2, pred);
}
template <class It1, class It2>
bool equal(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2) {
  return std::equal(p, first, last, second, last2, equal_to<>());
}
template <class It1, class It2, class C>
bool lexicographical_compare(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t n1 = static_cast<size_t>(last - first), n2 = static_cast<size_t>(last2 - second), n = n1 < n2 ? n1 : n2;
    // where the two differ: neither element is before the other one until there
    const size_t at = nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::differ_get<It1, It2, nfcxx_stdpar::neither<C>>{first, second, {comp}, n}, nfcxx_stdpar::least{});
    return at == n ? n1 < n2 : static_cast<bool>(comp(first[at], second[at]));
  } else {
    return std::lexicographical_compare(first, last, second, last2, comp);
  }
}
template <class It1, class It2>
bool lexicographical_compare(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2) {
  return std::lexicographical_compare(p, first, last, second, last2, less<>());
}
template <class It, class P>
bool is_partitioned(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::find_if(p, std::find_if_not(p, first, last, pred), last, pred) == last;
}

// ---- the elements that are kept: two launches over pieces of the range ----
template <class It, class Out, class P>
Out copy_if(NFCXX_PAR_UNSEQ , It first, It last, Out out, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>)
    return out + nfcxx_stdpar::compact_indices<It, Out, Out, nfcxx_stdpar::keep_if<It, P>, false>(first, out, out, static_cast<size_t>(last - first), {first, pred});
  else
    return std::copy_if(first, last, out, pred);
}
template <class It, class Out, class P>
Out remove_copy_if(NFCXX_PAR_UNSEQ , It first, It last, Out out, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>)
    return out + nfcxx_stdpar::compact_indices<It, Out, Out, nfcxx_stdpar::keep_if_not<It, P>, false>(first, out, out, static_cast<size_t>(last - first), {first, pred});
  else
    return std::remove_copy_if(first, last, out, pred);
}
template <class It, class Out, class T>
Out remove_copy(NFCXX_PAR_UNSEQ p, It first, It last, Out out, const T &value) {
  return std::remove_copy_if(p, first, last, out, nfcxx_stdpar::equals<T>{value});
}
template <class It, class Out, class P>
Out unique_copy(NFCXX_PAR_UNSEQ , It first, It last, Out out, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>)
    return out + nfcxx_stdpar::compact_indices<It, Out, Out, nfcxx_stdpar::keep_first_of_run<It, P>, false>(first, out, out, static_cast<size_t>(last - first), {first, pred});
  else
    return std::unique_copy(first, last, out, pred);
}
template <class It, class Out>
Out unique_copy(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  return std::unique_copy(p, first, last, out, equal_to<>());
}
template <class It, class Out1, class Out2, class P>
pair<Out1, Out2> partition_copy(NFCXX_PAR_UNSEQ , It first, It last, Out1 yes, Out2 no, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out1> && nfcxx_stdpar::random_access<Out2>) {
    const size_t n = static_cast<size_t>(last - first);
    const size_t kept = nfcxx_stdpar::compact_indices<It, Out1, Out2, nfcxx_stdpar::keep_if<It, P>, true>(first, yes, no, n, {first, pred});
    return {yes + kept, no + (n - kept)};
  } else {
    return std::partition_copy(first, last, yes, no, pred);
  }
}
template <class It, class P>
It remove_if(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 4096) return std::remove_if(first, last, pred);
    return first + nfcxx_stdpar::compact_in_place<It, nfcxx_stdpar::keep_if_not<It, P>, false>(first, n, {first, pred});
  } else {
    return std::remove_if(first, last, pred);
  }
}
template <class It, class T>
It remove(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  return std::remove_if(p, first, last, nfcxx_stdpar::equals<T>{value});
}
template <class It, class P>
It unique(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 4096) return std::unique(first, last, pred);
    return first + nfcxx_stdpar::compact_in_place<It, nfcxx_stdpar::keep_first_of_run<It, P>, false>(first, n, {first, pred});
  } else {
    return std::unique(first, last, pred);
  }
}
template <class It>
It unique(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::unique(p, first, last, equal_to<>());
}
template <class It, class P>
It stable_partition(NFCXX_PAR_UNSEQ , It first, It last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 4096) return std::stable_partition(first, last, pred);
    return first + nfcxx_stdpar::compact_in_place<It, nfcxx_stdpar::keep_if<It, P>, true>(first, n, {first, pred});
  } else {
    return std::stable_partition(first, last, pred);
  }
}
template <class It, class P>
It partition(NFCXX_PAR_UNSEQ p, It first, It last, P pred) {
  return std::stable_partition(p, first, last, pred);
}

// ---- two sorted ranges into one ----
template <class It1, class It2, class Out, class C>
Out merge(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, Out out, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>) {
    const size_t na = static_cast<size_t>(last - first), nb = static_cast<size_t>(last2 - second), n = na + nb;
    if (n == 0) return out;
    const size_t tasks = nfcxx_stdpar::task_count(n, 2048);
    nfcxx_stdpar::launch_tasks(nfcxx_stdpar::merge_body<It1, It2, Out, C>{first, second, out, comp, na, nb, (n + tasks - 1) / tasks}, tasks);
    return out + n;
  } else {
    return std::merge(first, last, second, last2, out, comp);
  }
}
template <class It1, class It2, class Out>
Out merge(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, Out out) {
  return std::merge(p, first, last, second, last2, out, less<>());
}

// ---- loops ----
template <class It, class P, class T>
void replace_if(NFCXX_PAR_UNSEQ , It first, It last, P pred, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::replace_body<It, P, T>{first, pred, value}, static_cast<size_t>(last - first));
  else
    std::replace_if(first, last, pred, value);
}
template <class It, class T>
void replace(NFCXX_PAR_UNSEQ p, It first, It last, const T &old, const T &value) {
  std::replace_if(p, first, last, nfcxx_stdpar::equals<T>{old}, value);
}
template <class It, class Out, class P, class T>
Out replace_copy_if(NFCXX_PAR_UNSEQ , It first, It last, Out out, P pred, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::replace_copy_body<It, Out, P, T>{first, out, pred, value}, n);
    return out + n;
  } else {
    return std::replace_copy_if(first, last, out, pred, value);
  }
}
template <class It, class Out, class T>
Out replace_copy(NFCXX_PAR_UNSEQ p, It first, It last, Out out, const T &old, const T &value) {
  return std::replace_copy_if(p, first, last, out, nfcxx_stdpar::equals<T>{old}, value);
}
template <class It, class Size, class Out>
Out copy_n(NFCXX_PAR_UNSEQ , It first, Size n, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    if (n <= 0) return out;
    nfcxx_stdpar::launch(nfcxx_stdpar::copy_body<It, Out>{first, out}, static_cast<size_t>(n));
    return out + n;
  } else {
    return std::copy_n(first, n, out);
  }
}
template <class It1, class It2>
It2 swap_ranges(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::swap_body<It1, It2>{first, second}, n);
    return second + n;
  } else {
    return std::swap_ranges(first, last, second);
  }
}
template <class It>
void reverse(NFCXX_PAR_UNSEQ , It first, It last) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::reverse_body<It>{first, n}, n / 2);
  } else {
    std::reverse(first, last);
  }
}
template <class It, class Out>
Out reverse_copy(NFCXX_PAR_UNSEQ , It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::reverse_copy_body<It, Out>{first, out, n}, n);
    return out + n;
  } else {
    return std::reverse_copy(first, last, out);
  }
}
template <class It, class Out, class Op>
Out adjacent_difference(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::difference_body<It, Out, Op>{first, out, op}, n);
    return out + n;
  } else {
    return std::adjacent_difference(first, last, out, op);
  }
}
template <class It, class Out>
Out adjacent_difference(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  return std::adjacent_difference(p, first, last, out, minus<>());
}

// (memory without objects yet: for a type that a copy of its bytes makes, the same loops)
template <class It, class T>
void uninitialized_fill(NFCXX_PAR_UNSEQ p, It first, It last, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>)
    std::fill(p, first, last, value);
  else
    std::uninitialized_fill(first, last, value);
}
template <class It, class Size, class T>
It uninitialized_fill_n(NFCXX_PAR_UNSEQ p, It first, Size n, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>)
    return std::fill_n(p, first, n, value);
  else
    return std::uninitialized_fill_n(first, n, value);
}
template <class It, class Out>
Out uninitialized_copy(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<typename iterator_traits<Out>::value_type>)
    return std::copy(p, first, last, out);
  else
    return std::uninitialized_copy(first, last, out);
}
template <class It, class Size, class Out>
Out uninitialized_copy_n(NFCXX_PAR_UNSEQ p, It first, Size n, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<typename iterator_traits<Out>::value_type>)
    return std::copy_n(p, first, n, out);
  else
    return std::uninitialized_copy_n(first, n, out);
}

// ---- scans: two launches over pieces of the range ----
template <class It, class Out, class Op, class U, class T>
Out transform_inclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op, U unary, T init) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), init, op, unary, true, true);
  else
    return std::transform_inclusive_scan(first, last, out, op, unary, init);
}
template <class It, class Out, class Op, class U>
Out transform_inclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, Op op, U unary) {
  using T = decay_t<decltype(unary(*first))>;
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T> && is_default_constructible_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), T(), op, unary, true, false);
  else
    return std::transform_inclusive_scan(first, last, out, op, unary);
}
template <class It, class Out, class T, class Op, class U>
Out transform_exclusive_scan(NFCXX_PAR_UNSEQ , It first, It last, Out out, T init, Op op, U unary) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<T>)
    return nfcxx_stdpar::scan_indices(first, out, static_cast<size_t>(last - first), init, op, unary, false, true);
  else
    return std::transform_exclusive_scan(first, last, out, init, op, unary);
}
template <class It, class Out, class Op, class T>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, Op op, T init) {
  return std::transform_inclusive_scan(p, first, last, out, op, nfcxx_stdpar::same{}, init);
}
template <class It, class Out, class Op>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, Op op) {
  return std::transform_inclusive_scan(p, first, last, out, op, nfcxx_stdpar::same{});
}
template <class It, class Out>
Out inclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  return std::transform_inclusive_scan(p, first, last, out, plus<>(), nfcxx_stdpar::same{});
}
template <class It, class Out, class T, class Op>
Out exclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, T init, Op op) {
  return std::transform_exclusive_scan(p, first, last, out, init, op, nfcxx_stdpar::same{});
}
template <class It, class Out, class T>
Out exclusive_scan(NFCXX_PAR_UNSEQ p, It first, It last, Out out, T init) {
  return std::transform_exclusive_scan(p, first, last, out, init, plus<>(), nfcxx_stdpar::same{});
}

// ---- searches for a sequence ----
template <class It, class It2, class P>
It search(NFCXX_PAR_UNSEQ , It first, It last, It2 s, It2 s_last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first), m = static_cast<size_t>(s_last - s);
    if (m == 0) return first;
    if (m > n) return last;
    const size_t at = nfcxx_stdpar::reduce_indices(n - m + 1, n, nfcxx_stdpar::match_get<It, It2, P>{first, s, pred, m, n}, nfcxx_stdpar::least{});
    return first + at;
  } else {
    return std::search(first, last, s, s_last, pred);
  }
}
template <class It, class It2>
It search(NFCXX_PAR_UNSEQ p, It first, It last, It2 s, It2 s_last) {
  return std::search(p, first, last, s, s_last, equal_to<>());
}
template <class It, class It2, class P>
It find_end(NFCXX_PAR_UNSEQ , It first, It last, It2 s, It2 s_last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first), m = static_cast<size_t>(s_last - s);
    if (m == 0 || m > n) return last;
    const size_t at = nfcxx_stdpar::reduce_indices(n - m + 1, size_t(0), nfcxx_stdpar::last_match_get<It, It2, P>{first, s, pred, m}, nfcxx_stdpar::greatest{});
    return at ? first + (at - 1) : last;
  } else {
    return std::find_end(first, last, s, s_last, pred);
  }
}
template <class It, class It2>
It find_end(NFCXX_PAR_UNSEQ p, It first, It last, It2 s, It2 s_last) {
  return std::find_end(p, first, last, s, s_last, equal_to<>());
}
template <class It, class Size, class T, class P>
It search_n(NFCXX_PAR_UNSEQ , It first, It last, Size count, const T &value, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (count <= 0) return first;
    const size_t m = static_cast<size_t>(count);
    if (m > n) return last;
    return first + nfcxx_stdpar::reduce_indices(n - m + 1, n, nfcxx_stdpar::run_get<It, T, P>{first, value, pred, m, n}, nfcxx_stdpar::least{});
  } else {
    return std::search_n(first, last, count, value, pred);
  }
}
template <class It, class Size, class T>
It search_n(NFCXX_PAR_UNSEQ p, It first, It last, Size count, const T &value) {
  return std::search_n(p, first, last, count, value, equal_to<>());
}
template <class It, class It2, class P>
It find_first_of(NFCXX_PAR_UNSEQ , It first, It last, It2 s, It2 s_last, P pred) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<It2>) {
    const size_t n = static_cast<size_t>(last - first), m = static_cast<size_t>(s_last - s);
    if (n == 0 || m == 0) return last;
    return first + nfcxx_stdpar::reduce_indices(n, n, nfcxx_stdpar::any_of_get<It, It2, P>{first, s, pred, m, n}, nfcxx_stdpar::least{});
  } else {
    return std::find_first_of(first, last, s, s_last, pred);
  }
}
template <class It, class It2>
It find_first_of(NFCXX_PAR_UNSEQ p, It first, It last, It2 s, It2 s_last) {
  return std::find_first_of(p, first, last, s, s_last, equal_to<>());
}

// ---- the tests of a heap ----
template <class It, class C>
It is_heap_until(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 2) return last;
    return first + nfcxx_stdpar::reduce_indices(n - 1, n, nfcxx_stdpar::not_heap_get<It, C>{first, comp, n}, nfcxx_stdpar::least{});
  } else {
    return std::is_heap_until(first, last, comp);
  }
}
template <class It>
It is_heap_until(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_heap_until(p, first, last, less<>());
}
template <class It, class C>
bool is_heap(NFCXX_PAR_UNSEQ p, It first, It last, C comp) {
  return std::is_heap_until(p, first, last, comp) == last;
}
template <class It>
bool is_heap(NFCXX_PAR_UNSEQ p, It first, It last) {
  return std::is_heap_until(p, first, last, less<>()) == last;
}

// ---- rotations: in place as three reversals ----
template <class It>
It rotate(NFCXX_PAR_UNSEQ p, It first, It middle, It last) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (first == middle) return last;
    if (middle == last) return first;
    std::reverse(p, first, middle);
    std::reverse(p, middle, last);
    std::reverse(p, first, last);
    return first + (last - middle);
  } else {
    return std::rotate(first, middle, last);
  }
}
template <class It, class Out>
Out rotate_copy(NFCXX_PAR_UNSEQ , It first, It middle, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::rotate_copy_body<It, Out>{first, out, static_cast<size_t>(middle - first), n}, n);
    return out + n;
  } else {
    return std::rotate_copy(first, middle, last, out);
  }
}

// ---- moves: for a type that a copy of its bytes makes, the copies ----
template <class It, class Out>
Out move(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>)
    return std::copy(p, first, last, out);
  else
    return std::move(first, last, out);
}
template <class It, class Out>
Out uninitialized_move(NFCXX_PAR_UNSEQ p, It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<typename iterator_traits<Out>::value_type>)
    return std::copy(p, first, last, out);
  else
    return std::uninitialized_move(first, last, out);
}
template <class It, class Size, class Out>
pair<It, Out> uninitialized_move_n(NFCXX_PAR_UNSEQ p, It first, Size n, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out> && is_trivially_copyable_v<typename iterator_traits<Out>::value_type>) {
    if (n <= 0) return {first, out};
    return {first + n, std::copy_n(p, first, n, out)};
  } else {
    return std::uninitialized_move_n(first, n, out);
  }
}

// ---- the set operations on sorted ranges ----
template <class It1, class It2, class C>
bool includes(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>) {
    const size_t na = static_cast<size_t>(last - first), nb = static_cast<size_t>(last2 - second);
    if (nb == 0) return true;
    if (nb > na) return false;
    using Keep = nfcxx_stdpar::set_keep<It2, It1, C, true>;
    return nfcxx_stdpar::reduce_indices(nb, nb, nfcxx_stdpar::not_kept_get<Keep>{Keep{second, first, comp, na}, nb}, nfcxx_stdpar::least{}) == nb;
  } else {
    return std::includes(first, last, second, last2, comp);
  }
}
template <class It1, class It2>
bool includes(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2) {
  return std::includes(p, first, last, second, last2, less<>());
}
template <class It1, class It2, class Out, class C>
Out set_intersection(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, Out out, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>)
    return out + nfcxx_stdpar::compact_indices<It1, Out, Out, nfcxx_stdpar::set_keep<It1, It2, C, true>, false>(
        first, out, out, static_cast<size_t>(last - first), {first, second, comp, static_cast<size_t>(last2 - second)});
  else
    return std::set_intersection(first, last, second, last2, out, comp);
}
template <class It1, class It2, class Out>
Out set_intersection(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, Out out) {
  return std::set_intersection(p, first, last, second, last2, out, less<>());
}
template <class It1, class It2, class Out, class C>
Out set_difference(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, Out out, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>)
    return out + nfcxx_stdpar::compact_indices<It1, Out, Out, nfcxx_stdpar::set_keep<It1, It2, C, false>, false>(
        first, out, out, static_cast<size_t>(last - first), {first, second, comp, static_cast<size_t>(last2 - second)});
  else
    return std::set_difference(first, last, second, last2, out, comp);
}
template <class It1, class It2, class Out>
Out set_difference(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, Out out) {
  return std::set_difference(p, first, last, second, last2, out, less<>());
}
// (these two go through a second array)
template <class It1, class It2, class Out, class C>
Out set_union(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, Out out, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out> &&
                is_trivially_copyable_v<typename iterator_traits<It2>::value_type>) {
    const size_t na = static_cast<size_t>(last - first), nb = static_cast<size_t>(last2 - second);
    if (na + nb < 4096) return std::set_union(first, last, second, last2, out, comp);
    return out + nfcxx_stdpar::union_indices(first, na, second, nb, out, comp);
  } else {
    return std::set_union(first, last, second, last2, out, comp);
  }
}
template <class It1, class It2, class Out>
Out set_union(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, Out out) {
  return std::set_union(p, first, last, second, last2, out, less<>());
}
template <class It1, class It2, class Out, class C>
Out set_symmetric_difference(NFCXX_PAR_UNSEQ , It1 first, It1 last, It2 second, It2 last2, Out out, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out> &&
                is_trivially_copyable_v<typename iterator_traits<It1>::value_type> && is_trivially_copyable_v<typename iterator_traits<It2>::value_type>) {
    const size_t na = static_cast<size_t>(last - first), nb = static_cast<size_t>(last2 - second);
    if (na + nb < 4096) return std::set_symmetric_difference(first, last, second, last2, out, comp);
    return out + nfcxx_stdpar::symmetric_indices(first, na, second, nb, out, comp);
  } else {
    return std::set_symmetric_difference(first, last, second, last2, out, comp);
  }
}
template <class It1, class It2, class Out>
Out set_symmetric_difference(NFCXX_PAR_UNSEQ p, It1 first, It1 last, It2 second, It2 last2, Out out) {
  return std::set_symmetric_difference(p, first, last, second, last2, out, less<>());
}
template <class It, class C>
void inplace_merge(NFCXX_PAR_UNSEQ , It first, It middle, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t na = static_cast<size_t>(middle - first), nb = static_cast<size_t>(last - middle);
    if (na + nb < 4096) std::inplace_merge(first, middle, last, comp);
    else nfcxx_stdpar::merge_in_place(first, na, nb, comp);
  } else {
    std::inplace_merge(first, middle, last, comp);
  }
}
template <class It>
void inplace_merge(NFCXX_PAR_UNSEQ p, It first, It middle, It last) {
  std::inplace_merge(p, first, middle, last, less<>());
}

// ---- sorts: both are the stable one ----
template <class It, class C>
void stable_sort(NFCXX_PAR_UNSEQ , It first, It last, C comp) {
  if constexpr (nfcxx_stdpar::random_access<It> && is_trivially_copyable_v<typename iterator_traits<It>::value_type>) {
    const size_t n = static_cast<size_t>(last - first);
    if (n < 4096) std::stable_sort(first, last, comp);
    else nfcxx_stdpar::sort_indices(first, n, comp);
  } else {
    std::stable_sort(first, last, comp);
  }
}
template <class It>
void stable_sort(NFCXX_PAR_UNSEQ p, It first, It last) {
  std::stable_sort(p, first, last, less<>());
}
template <class It, class C>
void sort(NFCXX_PAR_UNSEQ p, It first, It last, C comp) {
  std::stable_sort(p, first, last, comp);
}
template <class It>
void sort(NFCXX_PAR_UNSEQ p, It first, It last) {
  std::stable_sort(p, first, last, less<>());
}
// (the whole range sorted is what these two ask for, and more)
template <class It, class C>
void nth_element(NFCXX_PAR_UNSEQ p, It first, It, It last, C comp) {
  std::stable_sort(p, first, last, comp);
}
template <class It>
void nth_element(NFCXX_PAR_UNSEQ p, It first, It, It last) {
  std::stable_sort(p, first, last, less<>());
}
template <class It, class C>
void partial_sort(NFCXX_PAR_UNSEQ p, It first, It, It last, C comp) {
  std::stable_sort(p, first, last, comp);
}
template <class It>
void partial_sort(NFCXX_PAR_UNSEQ p, It first, It, It last) {
  std::stable_sort(p, first, last, less<>());
}

}  // namespace std
