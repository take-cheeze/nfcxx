/* linux_csky: the front end predefines these from its host's types; csky-elf-gcc has no _Float16, __float128 or bfloat16,
   and libstdc++ would name types it does not declare */
#undef __STDCPP_BFLOAT16_T__
#undef __STDCPP_FLOAT16_T__
#undef __STDCPP_FLOAT128_T__
