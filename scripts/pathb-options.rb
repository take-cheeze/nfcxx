# The options that change what a program means, and the ones Path B does not implement (docs/notes/cxx-driver.md, "Options Path B does not know"). The argument loops
# (scripts/nfcxx-pathb.rb, scripts/nfcxx-loop.rb) leave an option they do not know in the link's list, where a -c compile never
# looks at it. verdict says what to do with it:
#   :ok       it has no effect to miss: a hint for GCC's optimizer, a diagnostics option, or what Path B does anyway
#   :refuse   it changes the layout of data or what the program does, so an object built without it would be wrong
#   :ignored  anything else: the compile goes on, with a warning (CMake's flag probes read it as "not supported")
#
# front_end: the options that are EDG's own switches, on both back ends (the argument loops call it). flags: the options that
# scripts/pathb-cc.rb takes, from the link's list.
module PathbOptions
  module_function

  # option => [the EDG option it sets or nil, the EDG options it takes back]. The last of a group wins, as with GCC.
  FRONT_END = {
    "-fno-rtti" => ["--no_rtti", ["--no_rtti"]], "-frtti" => [nil, ["--no_rtti"]],
    "-fno-exceptions" => ["--no_exceptions", ["--no_exceptions"]], "-fexceptions" => [nil, ["--no_exceptions"]],
    "-fshort-enums" => ["--short_enums", ["--short_enums"]], "-fno-short-enums" => [nil, ["--short_enums"]],
    "-funsigned-bitfields" => ["--unsigned_bit_fields", ["--unsigned_bit_fields"]],
    "-fno-signed-bitfields" => ["--unsigned_bit_fields", ["--unsigned_bit_fields"]],
    "-fsigned-bitfields" => [nil, ["--unsigned_bit_fields"]], "-fno-unsigned-bitfields" => [nil, ["--unsigned_bit_fields"]],
    "-fno-char8_t" => ["--no_char8_t", ["--no_char8_t", "--char8_t"]], "-fchar8_t" => ["--char8_t", ["--no_char8_t", "--char8_t"]],
    "-fno-pack-struct" => [nil, ["--pack_alignment="]],
    "-fcppamp" => ["--cppamp", ["--cppamp"]], "-fno-cppamp" => [nil, ["--cppamp"]],
    "-w" => ["-w", ["-w"]]
  }.freeze

  # the EDG options that pathb-cc and pathb-dump pass on, those of C++ alone, and GCC's spelling of the ones a C input needs too
  CXX_ONLY = %w[--no_rtti --no_exceptions --no_char8_t --char8_t --cppamp].freeze
  C_SPELLING = { "--short_enums" => "-fshort-enums", "--unsigned_bit_fields" => "-funsigned-bitfields" }.freeze

  # changes DIAG (the EDG options of the compile) for OPTION; false when it is not one of these
  def front_end(diag, option)
    if option == "-fpack-struct" || option.start_with?("-fpack-struct=")
      set = "--pack_alignment=#{option == "-fpack-struct" ? "1" : option.delete_prefix("-fpack-struct=")}"
      undo = ["--pack_alignment="]
    elsif FRONT_END.key?(option)
      set, undo = FRONT_END[option]
    else
      return false
    end
    diag.reject! { |d| undo.any? { |u| u.end_with?("=") ? d.start_with?(u) : d == u } }
    diag << set if set
    true
  end

  # EDG's options for a driver standard: --c++NN is strict (__STRICT_ANSI__), and --gnu++NN (-std=gnu++NN) is it with GNU's extensions
  def edg_std(std)
    std.start_with?("--gnu") ? ["--c#{std.delete_prefix("--gnu")}", "--no_strict_gnu"] : [std]
  end

  # EDG defines __STRICT_ANSI__ for a strict standard on Linux only; on macOS the driver does, as clang under -std=c++NN
  def strict_ansi(std, darwin)
    darwin && !std.start_with?("--gnu") ? ["-D__STRICT_ANSI__=1"] : []
  end

  # the options of DIAG that a C input compiled by gcc (the gcc back end's) needs to have the C++ side's layout
  def c_options(diag)
    diag.filter_map do |d|
      d.start_with?("--pack_alignment=") ? "-fpack-struct=#{d.delete_prefix("--pack_alignment=")}" : C_SPELLING[d]
    end
  end

  # the stack protector: a guard word between a function's locals and its return address, checked before it returns (qbe -G,
  # x86-64 and arm64 Linux). -fstack-protector guards what -strong does: every function that keeps a local in memory.
  STACK_PROTECTOR = { "-fstack-protector" => "strong", "-fstack-protector-strong" => "strong", "-fstack-protector-all" => "all",
                      "-fno-stack-protector" => nil }.freeze
  AUTO_INIT = %w[-ftrivial-auto-var-init=zero -ftrivial-auto-var-init=pattern -ftrivial-auto-var-init=uninitialized].freeze

  # whether plain char is signed (without one: the ABI's choice, unsigned on arm64 Linux; scripts/pathb-cc.rb)
  CHAR_SIGN = %w[-fsigned-char -funsigned-char -fno-signed-char -fno-unsigned-char].freeze

  def stack_protector_host?
    `uname -s`.chomp == "Linux" && %w[x86_64 aarch64].include?(`uname -m`.chomp)
  end

  # -fopenmp (docs/notes/pathb-openmp.md): the pragmas are compiled where the host has gcc's libgomp
  OPENMP = %w[-fopenmp -fno-openmp].freeze

  def openmp?(options)
    options.reverse.find { |x| OPENMP.include?(x) } == "-fopenmp" && stack_protector_host?
  end

  # what the message of a build that goes to the gcc backend adds: its C++ front end drops the pragmas
  def openmp_note(options)
    openmp?(options) ? "; `#pragma omp` has no effect there" : ""
  end

  # GCC's options that decide which callers a call stack shows. The gcc backend's C compiles take them as they are. Path B has
  # frame pointers either way, and leaves out the tail calls for -fno-optimize-sibling-calls (qbe -S).
  FRAMES = %w[-fno-omit-frame-pointer -fomit-frame-pointer -fno-optimize-sibling-calls -foptimize-sibling-calls].freeze

  # what a build that Path B could not make adds in front of its options for the gcc backend: the frame pointers that Path B's
  # code has, so that the back end a program ends up with does not shorten its stacks. An option that was given is later and wins.
  FALLBACK = %w[-fno-omit-frame-pointer].freeze

  # scripts/pathb-cc.rb's options for the options of the link's list (the last of a group wins)
  def flags(options)
    out = []
    guard = options.reverse.find { |x| STACK_PROTECTOR.key?(x) }
    out << "--stack-protector=#{STACK_PROTECTOR[guard]}" if guard && STACK_PROTECTOR[guard] && stack_protector_host?
    init = options.reverse.find { |x| AUTO_INIT.include?(x) }
    out << init if init
    sign = options.reverse.find { |x| CHAR_SIGN.include?(x) }
    out << sign if sign
    trapv = options.reverse.find { |x| x == "-ftrapv" || x == "-fno-trapv" }
    out << "--overflow=trap" if trapv == "-ftrapv"
    # a program for a machine where page 0 can be mapped: the null checks stay tests, not faults (pathb-cc.rb)
    nulls = options.reverse.find { |x| x == "-fno-delete-null-pointer-checks" || x == "-fdelete-null-pointer-checks" }
    out << "--no-null-faults" if nulls == "-fno-delete-null-pointer-checks"
    out << "--openmp" if openmp?(options)
    sibling = options.reverse.find { |x| x.end_with?("optimize-sibling-calls") }
    out << "--no-sibling-calls" if sibling == "-fno-optimize-sibling-calls"
    out.concat(math(options))
    report = options.reverse.find { |x| VEC_REPORT.key?(x) }
    out << "--vec-report=#{VEC_REPORT[report]}" if report
    out
  end

  NO_BUILTIN = %w[-fno-builtin-sqrt -fno-builtin-sqrtf -fno-builtin-fmin -fno-builtin-fminf -fno-builtin-fmax -fno-builtin-fmaxf].freeze

  # What tools/pathb-cg may do with sqrt, fmin and fmax (docs/notes/pathb-cg.md, "Floats"), and with sums of floats
  # (-fassociative-math itself is the argument loops'). The last of a pair wins; -ffast-math sets both.
  def math(options)
    last = ->(on, off) { on.include?(options.reverse.find { |x| on.include?(x) || off.include?(x) }) }
    out = []
    if last.call(%w[-fno-builtin -ffreestanding], %w[-fbuiltin -fhosted]) || options.any? { |x| NO_BUILTIN.include?(x) } then out << "--math=lib"
    elsif last.call(%w[-fno-math-errno -ffast-math], %w[-fmath-errno -fno-fast-math]) then out << "--math=noerrno"
    end
    out << "--vectorize-assoc" if last.call(%w[-ffast-math -funsafe-math-optimizations], %w[-fno-fast-math -fno-unsafe-math-optimizations -fno-associative-math])
    # -ffp-contract=fast (or -ffast-math, which implies it): pathb-cc.rb contracts a product and a sum into one FMA.
    # The last of the two settings wins, as with gcc; forward it verbatim (pathb-cc clears it on any other setting).
    contract = options.reverse.find { |x| x.start_with?("-ffp-contract=") || x == "-ffast-math" || x == "-fno-fast-math" }
    out << "-ffp-contract=fast" if contract == "-ffp-contract=fast" || contract == "-ffast-math"
    out
  end

  # GCC's options for a report of the loops that are vectorized and of those that are not, on the standard error output
  VEC_REPORT = { "-fopt-info" => "optimized", "-fopt-info-vec" => "optimized", "-fopt-info-vec-optimized" => "optimized",
                 "-fopt-info-vec-missed" => "missed", "-fopt-info-vec-all" => "all" }.freeze

  # The -march= names of x86-64 processors with AVX2, and the options that have it in them.
  AVX2_ARCH = %w[
    x86-64-v3 x86-64-v4 core-avx2 haswell broadwell skylake* cannonlake icelake* cascadelake cooperlake tigerlake rocketlake sapphirerapids
    emeraldrapids graniterapids* alderlake raptorlake meteorlake gracemont arrowlake* lunarlake pantherlake sierraforest grandridge
    clearwaterforest knl knm bdver4 znver*
  ].freeze

  # Do the -m options of a compile (in their order) let the vectorizer use AVX2? As with GCC, -mavx2 and -mno-avx2 win over any -march=.
  # -mprefer-vector-width=128 asks for the short vectors.
  def avx2?(isa)
    return false if isa.reverse.find { |x| x.start_with?("-mprefer-vector-width=") } == "-mprefer-vector-width=128"

    said = isa.reverse.find { |x| x == "-mavx2" || x == "-mno-avx2" || x == "-mno-avx" || x.start_with?("-mavx512") }
    return said == "-mavx2" || said.start_with?("-mavx512") if said

    arch = isa.reverse.find { |x| x.start_with?("-march=") }
    return false unless arch

    name = arch.delete_prefix("-march=")
    name == "native" ? host_avx2? : match?(AVX2_ARCH, name)
  end

  def host_avx2?
    host_flags.include?("avx2")
  end

  def host_flags
    File.read("/proc/cpuinfo").lines.find { |l| l.start_with?("flags") }.to_s.split
  rescue SystemCallError
    []
  end

  # Those with AVX-512 DQ and VL.
  AVX512_ARCH = %w[
    x86-64-v4 skylake-avx512 cannonlake icelake* cascadelake cooperlake tigerlake rocketlake sapphirerapids emeraldrapids graniterapids*
    znver4 znver5
  ].freeze

  # And products and signed shifts of 64-bit lanes (vpmullq, vpsraq at 16 and 32 bytes: AVX-512 DQ and VL), where AVX2 may be used?
  # -mno-avx512f, -mno-avx512dq and -mno-avx512vl say no; -mavx512dq with -mavx512vl, or a -march= name with them, yes.
  def avx512?(isa)
    return false unless avx2?(isa)

    %w[f dq vl].each do |x|
      said = isa.reverse.find { |o| o == "-mavx512#{x}" || o == "-mno-avx512#{x}" }
      return false if said == "-mno-avx512#{x}"
    end
    return true if isa.include?("-mavx512dq") && isa.include?("-mavx512vl")

    arch = isa.reverse.find { |x| x.start_with?("-march=") }
    return false unless arch

    name = arch.delete_prefix("-march=")
    name == "native" ? host_flags.include?("avx512dq") && host_flags.include?("avx512vl") : match?(AVX512_ARCH, name)
  end

  # Do the -m options of a compile let the code generator contract a * b + c into one FMA instruction? As with GCC,
  # -mfma (which implies AVX) wins over any -march=, and every -march= name with AVX2 has FMA in it.
  def fma?(isa)
    said = isa.reverse.find { |x| x == "-mfma" || x == "-mno-fma" }
    return said == "-mfma" if said

    arch = isa.reverse.find { |x| x.start_with?("-march=") }
    return false unless arch

    name = arch.delete_prefix("-march=")
    name == "native" ? host_flags.include?("fma") : match?(AVX2_ARCH, name)
  end

  # scripts/pathb-cc.rb's options for the -m options
  def machine_flags(isa)
    out = []
    out << "--fma" if fma?(isa)
    return out unless avx2?(isa)

    return out + ["--avx2"] unless avx512?(isa)

    # zmm registers only where asked for, as GCC's default for the processors that have them is 32 bytes
    wide = isa.reverse.find { |x| x.start_with?("-mprefer-vector-width=") } == "-mprefer-vector-width=512"
    return out + ["--avx2", "--avx512"] unless wide

    out + ["--avx2", "--avx512", avx512bw?(isa) ? "--zmmbw" : "--zmm"]
  end

  # And instructions on bytes and halves at 64 bytes (AVX-512 BW), where avx512? says yes: -mavx512bw, or a -march= name of AVX512_ARCH
  # (all of which have it).
  def avx512bw?(isa)
    said = isa.reverse.find { |o| o == "-mavx512bw" || o == "-mno-avx512bw" }
    return said == "-mavx512bw" if said

    arch = isa.reverse.find { |x| x.start_with?("-march=") }
    return false unless arch

    name = arch.delete_prefix("-march=")
    name == "native" ? host_flags.include?("avx512bw") : match?(AVX512_ARCH, name)
  end

  REFUSED = %w[
    -fshort-double -fnon-call-exceptions -freg-struct-return -fpcc-struct-return -fleading-underscore -fgnu-tm -fopenacc*
    -fabi-version=* -fsplit-stack -fcall-used-* -fcall-saved-* -ffixed-*
  ].freeze

  OK = %w[
    -fPIC -fpic -fPIE -fpie -fno-pic -fno-PIC -fno-pie -fno-PIE -fuse-ld=*
    -fstrict-aliasing -fstrict-overflow -fno-strict-overflow -fcommon -fno-common -fident -fno-ident -fplt -fno-plt -fbuiltin
    -fno-builtin -fno-builtin-* -fsemantic-interposition -fno-semantic-interposition -fgnu-unique -fno-gnu-unique
    -fasynchronous-unwind-tables -fno-asynchronous-unwind-tables -funwind-tables -fno-unwind-tables
    -fno-stack-clash-protection -fno-stack-check -fcf-protection=none -fno-cf-protection
    -ffast-math -funsafe-math-optimizations -ffinite-math-only -freciprocal-math -fno-signed-zeros -fsigned-zeros
    -fmath-errno -fno-math-errno -ftrapping-math -fno-trapping-math -fno-rounding-math -ffp-contract=*
    -fno-fast-math -fno-finite-math-only -fno-unsafe-math-optimizations
    -finline* -fno-inline* -fkeep-* -funroll-* -fno-unroll-* -ftree-* -fno-tree-* -fipa-* -fno-ipa-* -fgcse* -fno-gcse*
    -foptimize-* -fno-optimize-* -fjump-tables -fno-jump-tables -fcrossjumping -fno-crossjumping -freorder-* -fno-reorder-*
    -fschedule-* -fno-schedule-* -falign-* -fno-align-* -fprefetch-loop-arrays -fmerge-constants -fno-merge-constants
    -fno-delete-null-pointer-checks -fdelete-null-pointer-checks -fconserve-stack -fstrict-flex-arrays*
    -flto* -fno-lto -ffat-lto-objects -fno-fat-lto-objects -fuse-linker-plugin -fno-use-linker-plugin -fno-zero-initialized-in-bss
    -fdiagnostics-* -fno-diagnostics-* -fcolor-diagnostics -fno-color-diagnostics -fansi-escape-codes -fmessage-length=*
    -fmax-errors=* -fshow-* -fno-show-* -fcaret-diagnostics -fno-caret-diagnostics -ftrack-macro-expansion* -ftemplate-*
    -fconstexpr-* -fvar-tracking* -fno-var-tracking* -fno-record-gcc-switches -fverbose-asm -fno-verbose-asm
    -fthreadsafe-statics -fno-threadsafe-statics -fenforce-eh-specs -fno-enforce-eh-specs -fuse-cxa-atexit
    -fcoroutines -fconcepts* -fsized-deallocation -faligned-new* -fvisibility-* -ftrapv -fno-trapv
    -fopt-info -fopt-info-vec -fopt-info-vec-optimized -fopt-info-vec-missed -fopt-info-vec-all -fassociative-math -fno-associative-math
    -fno-short-double -fno-non-call-exceptions -fno-openmp -fno-openmp-simd
  ].freeze

  def match?(patterns, option)
    patterns.any? { |p| p.end_with?("*") ? option.start_with?(p.chomp("*")) : option == p }
  end

  # the options this file decides: -f* and --*. The others in the link's list (-l, -L, -static, -s, ...) are the linker's.
  # A -Q... (clang's -Qunused-arguments) is one too: gcc does not have it, and a configure check asks (CMake takes the warning for a no).
  # So is a -wd981 (Intel's: gcc has -w alone, and the link that gcc does refuses it).
  def verdict(option)
    return :ignored if option.start_with?("-Q", "-w") && option.size > 2 && !option.start_with?("-wrapper")
    return :ok unless option.start_with?("-f") || option.start_with?("--")
    return :refuse if match?(REFUSED, option)
    return :ok if AUTO_INIT.include?(option) || CHAR_SIGN.include?(option)
    return option == "-fno-stack-protector" || stack_protector_host? ? :ok : :ignored if STACK_PROTECTOR.key?(option)
    return :ok if match?(OK, option) || (option == "-fopenmp" && stack_protector_host?)

    :ignored
  end

  # the message of the first option that is refused, or nil
  def refusal(options)
    bad = options.find { |x| verdict(x) == :refuse }
    bad && "nfcxx: #{bad} is not implemented on Path B, and the program would differ without it"
  end

  def warnings(options)
    options.select { |x| verdict(x) == :ignored }.uniq.map do |x|
      next "nfcxx: warning: unknown option #{x} ignored" unless x.start_with?("-fopenmp")

      "nfcxx: warning: unknown option #{x} ignored: OpenMP pragmas have no effect, and their code runs on one thread"
    end
  end
end
