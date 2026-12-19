/* linux_csky: the front end predefines these from its host's types; csky-elf-gcc has no _Float16, __float128 or bfloat16,
   and libstdc++ would name types it does not declare */
#undef __STDCPP_BFLOAT16_T__
#undef __STDCPP_FLOAT16_T__
#undef __STDCPP_FLOAT128_T__
/* the front end takes linux_csky for a Linux target: bare metal is not one, and csky-elf-gcc defines none of these */
#undef __linux__
#undef __linux
#undef linux
#undef __unix__
#undef __unix
#undef unix
#undef __gnu_linux__
/* <float.h> reads these; the front end predefines some of them empty, or with its host's values */
#undef __DBL_DECIMAL_DIG__
#define __DBL_DECIMAL_DIG__ 17
#undef __DBL_DENORM_MIN__
#define __DBL_DENORM_MIN__ ((double)4.9406564584124654e-324L)
#undef __DBL_DIG__
#define __DBL_DIG__ 15
#undef __DBL_EPSILON__
#define __DBL_EPSILON__ ((double)2.2204460492503131e-16L)
#undef __DBL_HAS_DENORM__
#define __DBL_HAS_DENORM__ 1
#undef __DBL_HAS_INFINITY__
#define __DBL_HAS_INFINITY__ 1
#undef __DBL_HAS_QUIET_NAN__
#define __DBL_HAS_QUIET_NAN__ 1
#undef __DBL_IS_IEC_60559__
#define __DBL_IS_IEC_60559__ 1
#undef __DBL_MANT_DIG__
#define __DBL_MANT_DIG__ 53
#undef __DBL_MAX_10_EXP__
#define __DBL_MAX_10_EXP__ 308
#undef __DBL_MAX__
#define __DBL_MAX__ ((double)1.7976931348623157e+308L)
#undef __DBL_MAX_EXP__
#define __DBL_MAX_EXP__ 1024
#undef __DBL_MIN_10_EXP__
#define __DBL_MIN_10_EXP__ (-307)
#undef __DBL_MIN__
#define __DBL_MIN__ ((double)2.2250738585072014e-308L)
#undef __DBL_MIN_EXP__
#define __DBL_MIN_EXP__ (-1021)
#undef __DBL_NORM_MAX__
#define __DBL_NORM_MAX__ ((double)1.7976931348623157e+308L)
#undef __DECIMAL_DIG__
#define __DECIMAL_DIG__ 17
#undef __FLT_DECIMAL_DIG__
#define __FLT_DECIMAL_DIG__ 9
#undef __FLT_DENORM_MIN__
#define __FLT_DENORM_MIN__ 1.4012984643248171e-45F
#undef __FLT_DIG__
#define __FLT_DIG__ 6
#undef __FLT_EPSILON__
#define __FLT_EPSILON__ 1.1920928955078125e-7F
#undef __FLT_EVAL_METHOD__
#define __FLT_EVAL_METHOD__ 0
#undef __FLT_EVAL_METHOD_TS_18661_3__
#define __FLT_EVAL_METHOD_TS_18661_3__ 0
#undef __FLT_HAS_DENORM__
#define __FLT_HAS_DENORM__ 1
#undef __FLT_HAS_INFINITY__
#define __FLT_HAS_INFINITY__ 1
#undef __FLT_HAS_QUIET_NAN__
#define __FLT_HAS_QUIET_NAN__ 1
#undef __FLT_IS_IEC_60559__
#define __FLT_IS_IEC_60559__ 1
#undef __FLT_MANT_DIG__
#define __FLT_MANT_DIG__ 24
#undef __FLT_MAX_10_EXP__
#define __FLT_MAX_10_EXP__ 38
#undef __FLT_MAX__
#define __FLT_MAX__ 3.4028234663852886e+38F
#undef __FLT_MAX_EXP__
#define __FLT_MAX_EXP__ 128
#undef __FLT_MIN_10_EXP__
#define __FLT_MIN_10_EXP__ (-37)
#undef __FLT_MIN__
#define __FLT_MIN__ 1.1754943508222875e-38F
#undef __FLT_MIN_EXP__
#define __FLT_MIN_EXP__ (-125)
#undef __FLT_NORM_MAX__
#define __FLT_NORM_MAX__ 3.4028234663852886e+38F
#undef __FLT_RADIX__
#define __FLT_RADIX__ 2
#undef __LDBL_DECIMAL_DIG__
#define __LDBL_DECIMAL_DIG__ 17
#undef __LDBL_DENORM_MIN__
#define __LDBL_DENORM_MIN__ 4.9406564584124654e-324L
#undef __LDBL_DIG__
#define __LDBL_DIG__ 15
#undef __LDBL_EPSILON__
#define __LDBL_EPSILON__ 2.2204460492503131e-16L
#undef __LDBL_HAS_DENORM__
#define __LDBL_HAS_DENORM__ 1
#undef __LDBL_HAS_INFINITY__
#define __LDBL_HAS_INFINITY__ 1
#undef __LDBL_HAS_QUIET_NAN__
#define __LDBL_HAS_QUIET_NAN__ 1
#undef __LDBL_IS_IEC_60559__
#define __LDBL_IS_IEC_60559__ 1
#undef __LDBL_MANT_DIG__
#define __LDBL_MANT_DIG__ 53
#undef __LDBL_MAX_10_EXP__
#define __LDBL_MAX_10_EXP__ 308
#undef __LDBL_MAX__
#define __LDBL_MAX__ 1.7976931348623157e+308L
#undef __LDBL_MAX_EXP__
#define __LDBL_MAX_EXP__ 1024
#undef __LDBL_MIN_10_EXP__
#define __LDBL_MIN_10_EXP__ (-307)
#undef __LDBL_MIN__
#define __LDBL_MIN__ 2.2250738585072014e-308L
#undef __LDBL_MIN_EXP__
#define __LDBL_MIN_EXP__ (-1021)
#undef __LDBL_NORM_MAX__
#define __LDBL_NORM_MAX__ 1.7976931348623157e+308L
