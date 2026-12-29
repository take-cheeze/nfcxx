The SPIR-V emitter of the SYCL path is one program again, `scripts/pathb-spirv-emit.rb`, run natively when built
(`scripts/setup-mrbbc-scripts.rb --script=pathb-spirv-emit`) and on CRuby otherwise. The C++ port and the
`NFCXX_SPIRV_EMITTER` setting are gone. The emitter is about twice as fast as before.
