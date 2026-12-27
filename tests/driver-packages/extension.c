/* the C++ names of __has_extension are none in C (upb takes cxx_alignof for the keyword alignof) */
#ifdef __has_extension   /* (gcc 14) */
#if __has_extension(cxx_alignof) || __has_extension(cxx_static_assert) || __has_feature(cxx_nullptr) || __has_extension(cxx_auto_type)
#error a C++ feature in C
#endif
#if !__has_extension(c_alignof) || !__has_extension(c_static_assert) || !__has_extension(cxx_binary_literals)
#error no C feature
#endif
#endif
int main(void) { return 0; }
