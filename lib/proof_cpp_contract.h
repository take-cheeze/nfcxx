// In-source contract and resource annotations for Path B proof verification (pathb-proof).
// Modeled after https://github.com/faithandbrave/proof_cpp (`include/proof_cpp_contract.h`).
// Expands pre/post/invariant/acquires/releases/allocates/frees/guarded_by/owns into
// GNU/Clang-style annotate attributes preserved in Path B IR under --proof.
#pragma once

#if defined(__cpp_contracts)
#  define PROOF_CPP_NATIVE_CONTRACTS 1
#else
#  define PROOF_CPP_NATIVE_CONTRACTS 0
#  define pre(...) __attribute__((annotate("pre:" #__VA_ARGS__)))
#  define post(...) __attribute__((annotate("post:" #__VA_ARGS__)))
#  define invariant(...) __attribute__((annotate("invariant:" #__VA_ARGS__)))
#endif

#if !defined(acquires)
#  define acquires(...) __attribute__((annotate("acquires:" #__VA_ARGS__)))
#  define releases(...) __attribute__((annotate("releases:" #__VA_ARGS__)))
#  define allocates(...) __attribute__((annotate("allocates:" #__VA_ARGS__)))
#  define frees(...) __attribute__((annotate("frees:" #__VA_ARGS__)))
#endif

#if !defined(guarded_by)
#  define guarded_by(...) __attribute__((annotate("guarded_by:" #__VA_ARGS__)))
#endif

#if !defined(owns)
#  define owns(...) __attribute__((annotate("owns:" #__VA_ARGS__)))
#endif

#if !defined(proof_assert)
#  ifdef __cplusplus
extern "C" void __proof_assert(int cond);
extern "C" void __proof_assume(int cond);
#  else
void __proof_assert(int cond);
void __proof_assume(int cond);
#  endif
#  define proof_assert(...) __proof_assert((int)(__VA_ARGS__))
#  define proof_assume(...) __proof_assume((int)(__VA_ARGS__))
#endif
