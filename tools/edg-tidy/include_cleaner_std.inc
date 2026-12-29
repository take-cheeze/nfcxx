/* The standard headers and the names each is the header to include for, as on
   cppreference.  A name may stand under several; any of them satisfies it.
   `cNAME` entries cover `NAME.h` too, and their names both with and without
   `std::`. */
static const struct {
  const char *header;
  const char *names;
} kCLibrary[] = {
    {"cassert", "assert"},
    {"cctype", "isalnum isalpha isblank iscntrl isdigit isgraph islower isprint ispunct isspace isupper isxdigit "
               "tolower toupper"},
    {"cerrno", "errno E2BIG EACCES EADDRINUSE EAGAIN EBADF EBUSY ECHILD EDOM EEXIST EFAULT EINTR EINVAL EIO EISDIR "
               "EMFILE ENAMETOOLONG ENOENT ENOMEM ENOSPC ENOSYS ENOTDIR ENOTEMPTY EPERM EPIPE ERANGE EWOULDBLOCK "
               "EINPROGRESS ETIMEDOUT ECONNREFUSED ECONNRESET"},
    {"cfloat", "FLT_MAX FLT_MIN FLT_EPSILON FLT_DIG DBL_MAX DBL_MIN DBL_EPSILON DBL_DIG LDBL_MAX LDBL_MIN "
               "LDBL_EPSILON"},
    {"cinttypes", "imaxabs imaxdiv imaxdiv_t strtoimax strtoumax PRId8 PRId16 PRId32 PRId64 PRIu8 PRIu16 PRIu32 "
                  "PRIu64 PRIx8 PRIx16 PRIx32 PRIx64 PRIX32 PRIX64 PRIi32 PRIi64 SCNd32 SCNd64 SCNu64 SCNx64 "
                  "PRIdPTR PRIuPTR PRIxPTR"},
    {"climits", "CHAR_BIT CHAR_MAX CHAR_MIN SCHAR_MAX SCHAR_MIN UCHAR_MAX SHRT_MAX SHRT_MIN USHRT_MAX INT_MAX "
                "INT_MIN UINT_MAX LONG_MAX LONG_MIN ULONG_MAX LLONG_MAX LLONG_MIN ULLONG_MAX MB_LEN_MAX"},
    {"clocale", "setlocale localeconv lconv LC_ALL LC_COLLATE LC_CTYPE LC_MONETARY LC_NUMERIC LC_TIME"},
    {"cmath", "abs acos asin atan atan2 ceil cos cosh exp exp2 fabs floor fmod frexp ldexp log log10 log2 log1p "
              "modf pow sin sinh sqrt cbrt tan tanh round lround llround trunc fmin fmax isnan isinf isfinite "
              "signbit hypot copysign nearbyint rint lrint fma remainder expm1 NAN INFINITY HUGE_VAL float_t "
              "double_t isnormal fpclassify fdim nextafter ceilf floorf sqrtf fabsf powf sinf cosf"},
    {"csetjmp", "setjmp longjmp jmp_buf"},
    {"csignal", "signal raise sig_atomic_t SIGABRT SIGFPE SIGILL SIGINT SIGSEGV SIGTERM SIG_DFL SIG_IGN SIG_ERR"},
    {"cstdarg", "va_list va_start va_arg va_end va_copy"},
    {"cstddef", "size_t ptrdiff_t nullptr_t max_align_t byte NULL offsetof"},
    {"cstdint", "int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t int_least8_t int_least16_t "
                "int_least32_t int_least64_t uint_least8_t uint_least16_t uint_least32_t uint_least64_t "
                "int_fast8_t int_fast16_t int_fast32_t int_fast64_t uint_fast8_t uint_fast16_t uint_fast32_t "
                "uint_fast64_t intptr_t uintptr_t intmax_t uintmax_t INT8_MAX INT16_MAX INT32_MAX INT64_MAX "
                "INT8_MIN INT16_MIN INT32_MIN INT64_MIN UINT8_MAX UINT16_MAX UINT32_MAX UINT64_MAX SIZE_MAX "
                "PTRDIFF_MAX INTPTR_MAX UINTPTR_MAX INTMAX_MAX UINTMAX_MAX INT64_C UINT64_C INT32_C UINT32_C"},
    {"cstdio", "size_t NULL FILE fpos_t stdin stdout stderr EOF BUFSIZ FILENAME_MAX FOPEN_MAX SEEK_SET SEEK_CUR "
               "SEEK_END TMP_MAX L_tmpnam remove rename tmpfile tmpnam fclose fflush fopen freopen setbuf setvbuf "
               "fprintf fscanf printf scanf snprintf sprintf sscanf vfprintf vfscanf vprintf vscanf vsnprintf "
               "vsprintf vsscanf fgetc fgets fputc fputs getc getchar putc putchar puts ungetc fread fwrite "
               "fgetpos fseek fsetpos ftell rewind clearerr feof ferror perror"},
    {"cstdlib", "size_t NULL div_t ldiv_t lldiv_t EXIT_FAILURE EXIT_SUCCESS RAND_MAX MB_CUR_MAX atof atoi atol "
                "atoll strtod strtof strtold strtol strtoll strtoul strtoull rand srand aligned_alloc calloc free "
                "malloc realloc abort atexit at_quick_exit exit _Exit getenv quick_exit system bsearch qsort abs "
                "labs llabs div ldiv lldiv mblen mbtowc wctomb mbstowcs wcstombs"},
    {"cstring", "size_t NULL memchr memcmp memcpy memmove memset strcat strchr strcmp strcoll strcpy strcspn "
                "strerror strlen strncat strncmp strncpy strpbrk strrchr strspn strstr strtok strxfrm"},
    {"ctime", "size_t NULL tm time_t clock_t timespec CLOCKS_PER_SEC clock difftime mktime time timespec_get "
              "asctime ctime gmtime localtime strftime"},
    {"cuchar", "size_t mbrtoc16 c16rtomb mbrtoc32 c32rtomb mbstate_t"},
    {"cwchar", "size_t NULL wchar_t wint_t mbstate_t WEOF WCHAR_MIN WCHAR_MAX wcslen wcscpy wcsncpy wcscmp wcsncmp "
               "wcschr wcsrchr wcsstr wmemcpy wmemset wmemcmp wmemchr wmemmove fwprintf wprintf swprintf mbrtowc "
               "wcrtomb"},
    {"cwctype", "iswalnum iswalpha iswdigit iswspace iswupper iswlower towlower towupper wint_t wctype_t"},
};

static const struct {
  const char *header;
  const char *names;
} kCppLibrary[] = {
    {"algorithm", "all_of any_of none_of for_each for_each_n find find_if find_if_not find_end find_first_of "
                  "adjacent_find count count_if mismatch equal is_permutation search search_n copy copy_n copy_if "
                  "copy_backward move_backward swap_ranges iter_swap transform replace replace_if replace_copy "
                  "replace_copy_if fill fill_n generate generate_n remove remove_if remove_copy remove_copy_if "
                  "unique unique_copy reverse reverse_copy rotate rotate_copy shuffle sample random_shuffle "
                  "is_partitioned partition stable_partition partition_copy partition_point sort stable_sort "
                  "partial_sort partial_sort_copy is_sorted is_sorted_until nth_element lower_bound upper_bound "
                  "equal_range binary_search merge inplace_merge includes set_union set_intersection "
                  "set_difference set_symmetric_difference push_heap pop_heap make_heap sort_heap is_heap "
                  "is_heap_until min max minmax min_element max_element minmax_element clamp "
                  "lexicographical_compare lexicographical_compare_three_way next_permutation prev_permutation "
                  "shift_left shift_right swap"},
    {"any", "any any_cast bad_any_cast make_any"},
    {"array", "array to_array begin end rbegin rend size empty data swap get tuple_size tuple_element"},
    {"atomic", "atomic atomic_ref atomic_flag memory_order memory_order_relaxed memory_order_acquire "
               "memory_order_release memory_order_acq_rel memory_order_seq_cst atomic_bool atomic_int "
               "atomic_size_t atomic_uint atomic_long atomic_uint64_t atomic_thread_fence atomic_load "
               "atomic_store"},
    {"bit", "bit_cast has_single_bit bit_ceil bit_floor bit_width rotl rotr countl_zero countl_one countr_zero "
            "countr_one popcount endian"},
    {"bitset", "bitset hash"},
    {"charconv", "from_chars to_chars chars_format from_chars_result to_chars_result"},
    {"chrono", "chrono chrono_literals literals"},
    {"compare", "strong_ordering weak_ordering partial_ordering compare_three_way"},
    {"complex", "complex real imag arg norm conj polar"},
    {"concepts", "same_as derived_from convertible_to integral floating_point signed_integral unsigned_integral "
                 "invocable predicate movable copyable regular semiregular equality_comparable totally_ordered"},
    {"condition_variable", "condition_variable condition_variable_any cv_status notify_all_at_thread_exit"},
    {"deque", "deque erase erase_if begin end rbegin rend size empty data swap"},
    {"exception", "exception exception_ptr bad_exception nested_exception current_exception rethrow_exception "
                  "make_exception_ptr terminate set_terminate uncaught_exception uncaught_exceptions "
                  "throw_with_nested rethrow_if_nested"},
    {"execution", "execution"},
    {"filesystem", "filesystem hash"},
    {"forward_list", "forward_list erase erase_if begin end size empty data swap"},
    {"fstream", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat ios ios_base streamsize streamoff streampos fstream ifstream ofstream filebuf wfstream wifstream wofstream basic_fstream basic_ifstream "
                "basic_ofstream basic_filebuf"},
    {"functional", "function bind bind_front ref cref reference_wrapper plus minus multiplies divides modulus "
                   "negate equal_to not_equal_to greater less greater_equal less_equal logical_and logical_or "
                   "logical_not bit_and bit_or bit_xor bit_not not_fn not1 not2 mem_fn invoke placeholders hash "
                   "bad_function_call default_searcher boyer_moore_searcher identity ranges"},
    {"future", "future promise async launch packaged_task shared_future future_status future_error future_errc"},
    {"initializer_list", "initializer_list begin end"},
    {"iomanip", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat setw setprecision setfill setbase put_time get_time put_money get_money quoted setiosflags "
                "resetiosflags"},
    {"ios", "ios ios_base basic_ios wios streampos streamoff streamsize boolalpha noboolalpha hex dec oct fixed "
            "scientific showbase noshowbase left right internal skipws noskipws uppercase nouppercase showpos "
            "noshowpos unitbuf nounitbuf showpoint noshowpoint hexfloat defaultfloat io_errc fpos"},
    {"iosfwd", "streambuf istream ostream iostream stringstream istringstream ostringstream stringbuf fstream "
               "ifstream ofstream filebuf ios char_traits allocator basic_ostream basic_istream basic_ios "
               "basic_string_view"},
    {"iostream", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat ios ios_base streamsize streamoff streampos cin cout cerr clog wcin wcout wcerr wclog endl ends flush ws ostream istream iostream"},
    {"istream", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat ios ios_base streamsize streamoff streampos istream iostream basic_istream basic_iostream wistream ws"},
    {"iterator", "iterator iterator_traits reverse_iterator move_iterator back_insert_iterator back_inserter "
                 "front_inserter inserter istream_iterator ostream_iterator istreambuf_iterator "
                 "ostreambuf_iterator advance distance next prev make_reverse_iterator make_move_iterator "
                 "begin end cbegin cend rbegin rend crbegin crend size ssize empty data input_iterator_tag "
                 "output_iterator_tag forward_iterator_tag bidirectional_iterator_tag random_access_iterator_tag "
                 "contiguous_iterator_tag"},
    {"limits", "numeric_limits float_round_style float_denorm_style"},
    {"list", "list erase erase_if begin end rbegin rend size empty data swap"},
    {"locale", "locale use_facet has_facet isspace isprint iscntrl isupper islower isalpha isdigit ispunct "
               "isxdigit isalnum isgraph toupper tolower ctype codecvt numpunct wstring_convert"},
    {"map", "map multimap erase_if begin end rbegin rend size empty swap"},
    {"memory", "unique_ptr shared_ptr weak_ptr make_unique make_shared allocate_shared make_unique_for_overwrite "
               "static_pointer_cast dynamic_pointer_cast const_pointer_cast reinterpret_pointer_cast "
               "enable_shared_from_this default_delete allocator allocator_traits pointer_traits addressof align "
               "assume_aligned uninitialized_copy uninitialized_fill uninitialized_fill_n uninitialized_copy_n "
               "uninitialized_move uninitialized_default_construct uninitialized_value_construct construct_at "
               "destroy destroy_at destroy_n auto_ptr bad_weak_ptr owner_less to_address allocator_arg "
               "allocator_arg_t uses_allocator hash"},
    {"memory_resource", "pmr"},
    {"mutex", "mutex recursive_mutex timed_mutex recursive_timed_mutex lock_guard unique_lock scoped_lock "
              "once_flag call_once lock try_lock defer_lock try_to_lock adopt_lock"},
    {"new", "nothrow nothrow_t bad_alloc bad_array_new_length launder align_val_t new_handler set_new_handler "
            "get_new_handler hardware_destructive_interference_size"},
    {"numeric", "accumulate reduce transform_reduce inner_product adjacent_difference partial_sum inclusive_scan "
                "exclusive_scan transform_inclusive_scan transform_exclusive_scan iota gcd lcm midpoint"},
    {"optional", "optional nullopt nullopt_t make_optional bad_optional_access hash"},
    {"ostream", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat ios ios_base streamsize streamoff streampos ostream iostream basic_ostream wostream endl ends flush"},
    {"queue", "queue priority_queue"},
    {"random", "random_device mt19937 mt19937_64 minstd_rand minstd_rand0 default_random_engine "
               "uniform_int_distribution uniform_real_distribution normal_distribution bernoulli_distribution "
               "binomial_distribution poisson_distribution exponential_distribution discrete_distribution "
               "seed_seq linear_congruential_engine mersenne_twister_engine knuth_b ranlux24 ranlux48 "
               "generate_canonical"},
    {"ranges", "ranges views"},
    {"ratio", "ratio milli micro nano kilo mega giga ratio_add ratio_multiply ratio_divide"},
    {"regex", "regex wregex basic_regex smatch cmatch wsmatch ssub_match csub_match sub_match match_results "
              "regex_match regex_search regex_replace regex_iterator sregex_iterator cregex_iterator "
              "sregex_token_iterator regex_token_iterator regex_error regex_constants regex_traits"},
    {"set", "set multiset erase_if begin end rbegin rend size empty swap"},
    {"shared_mutex", "shared_mutex shared_timed_mutex shared_lock"},
    {"source_location", "source_location"},
    {"span", "span as_bytes as_writable_bytes dynamic_extent"},
    {"sstream", "left right internal fixed scientific hex dec oct boolalpha noboolalpha showbase noshowbase showpoint noshowpoint showpos noshowpos skipws noskipws uppercase nouppercase unitbuf nounitbuf hexfloat defaultfloat ios ios_base streamsize streamoff streampos stringstream istringstream ostringstream stringbuf wstringstream wistringstream wostringstream "
                "basic_stringstream basic_istringstream basic_ostringstream basic_stringbuf"},
    {"stack", "stack"},
    {"stdexcept", "logic_error domain_error invalid_argument length_error out_of_range runtime_error range_error "
                  "overflow_error underflow_error"},
    {"streambuf", "streambuf wstreambuf basic_streambuf"},
    {"string", "string_view string wstring u8string u16string u32string basic_string char_traits to_string to_wstring stoi "
               "stol stoll stoul stoull stof stod stold getline erase erase_if begin end rbegin rend size empty "
               "data swap hash literals string_literals pmr"},
    {"string_view", "string_view wstring_view u16string_view u32string_view u8string_view basic_string_view hash "
                    "literals string_view_literals"},
    {"system_error", "error_code error_condition error_category system_error errc system_category "
                     "generic_category make_error_code make_error_condition is_error_code_enum hash"},
    {"thread", "thread jthread this_thread hash"},
    {"tuple", "tuple make_tuple tie forward_as_tuple tuple_cat get tuple_size tuple_size_v tuple_element "
              "tuple_element_t apply make_from_tuple ignore"},
    {"type_traits", "enable_if enable_if_t is_same is_same_v decay decay_t remove_reference remove_reference_t "
                    "remove_cv remove_cv_t remove_const remove_const_t remove_pointer remove_pointer_t "
                    "conditional conditional_t integral_constant true_type false_type bool_constant is_integral "
                    "is_integral_v is_floating_point is_floating_point_v is_arithmetic is_arithmetic_v is_signed "
                    "is_signed_v is_unsigned is_unsigned_v is_pointer is_pointer_v is_reference is_reference_v "
                    "is_const is_const_v is_enum is_enum_v is_class is_class_v is_base_of is_base_of_v "
                    "is_convertible is_convertible_v is_trivially_copyable is_trivially_copyable_v "
                    "is_constructible is_constructible_v is_nothrow_move_constructible "
                    "is_nothrow_move_constructible_v is_default_constructible is_copy_constructible "
                    "is_move_constructible is_array is_array_v is_void is_void_v void_t underlying_type "
                    "underlying_type_t make_signed make_signed_t make_unsigned make_unsigned_t invoke_result "
                    "invoke_result_t common_type common_type_t add_pointer_t add_const_t "
                    "add_lvalue_reference_t remove_cvref_t is_invocable is_invocable_v is_invocable_r_v "
                    "conjunction disjunction negation conjunction_v disjunction_v negation_v alignment_of "
                    "aligned_storage aligned_storage_t is_constant_evaluated type_identity type_identity_t "
                    "underlying_type_t is_lvalue_reference_v is_rvalue_reference_v extent remove_extent_t hash"},
    {"typeindex", "type_index hash"},
    {"typeinfo", "type_info bad_cast bad_typeid"},
    {"unordered_map", "unordered_map unordered_multimap erase_if begin end size empty swap"},
    {"unordered_set", "unordered_set unordered_multiset erase_if begin end size empty swap"},
    {"utility", "pair make_pair swap exchange forward move move_if_noexcept declval as_const to_underlying "
                "in_place in_place_t in_place_type in_place_type_t in_place_index in_place_index_t "
                "piecewise_construct piecewise_construct_t integer_sequence index_sequence make_index_sequence "
                "make_integer_sequence index_sequence_for rel_ops cmp_equal cmp_less unreachable get tuple_size "
                "tuple_element"},
    {"valarray", "valarray slice gslice"},
    {"variant", "variant visit get get_if holds_alternative monostate bad_variant_access variant_size "
                "variant_size_v variant_alternative variant_alternative_t variant_npos hash"},
    {"vector", "vector erase erase_if begin end rbegin rend size empty data swap hash"},
    {"version", ""},
};
