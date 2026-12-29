The two SPIR-V emitters of the SYCL path give the same output again. The default C++ port now drops exception tables and
rounds `FLT_MAX` as the Ruby does, and the Ruby keeps a `let` defined once as an SSA value as the port does.
