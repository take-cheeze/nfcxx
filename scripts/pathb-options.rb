# The options Path B does not implement (docs/notes/cxx-driver.md, "Options Path B does not know"). The argument loops
# (scripts/nfcxx-pathb.rb, scripts/nfcxx-loop.rb) leave an option they do not know in the link's list, where a -c compile never
# looks at it. verdict says what to do with it:
#   :ok       it has no effect to miss: a hint for GCC's optimizer, a diagnostics option, or what Path B does anyway
#   :refuse   it changes the layout of data or what the program does, so an object built without it would be wrong
#   :ignored  anything else: the compile goes on, with a warning (CMake's flag probes read it as "not supported")
module PathbOptions
  module_function

  REFUSED = %w[
    -fshort-enums -fpack-struct* -fshort-double -funsigned-bitfields -fno-signed-bitfields -ftrapv -fnon-call-exceptions
    -ftrivial-auto-var-init=pattern -fno-char8_t -freg-struct-return -fpcc-struct-return -fleading-underscore -fgnu-tm -fopenacc*
    -fabi-version=* -fsplit-stack -fcall-used-* -fcall-saved-* -ffixed-*
  ].freeze

  OK = %w[
    -fopenmp -fopenmp-simd -fPIC -fpic -fPIE -fpie -fno-pic -fno-PIC -fno-pie -fno-PIE -fuse-ld=* -fexceptions -frtti
    -fstrict-aliasing -fstrict-overflow -fno-strict-overflow -fcommon -fno-common -fident -fno-ident -fplt -fno-plt -fbuiltin
    -fno-builtin -fno-builtin-* -fsemantic-interposition -fno-semantic-interposition -fgnu-unique -fno-gnu-unique
    -fasynchronous-unwind-tables -fno-asynchronous-unwind-tables -funwind-tables -fno-unwind-tables
    -fno-stack-protector -fno-stack-clash-protection -fno-stack-check -fcf-protection=none -fno-cf-protection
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
    -fthreadsafe-statics -fno-threadsafe-statics -fenforce-eh-specs -fno-enforce-eh-specs -fuse-cxa-atexit -fchar8_t
    -fcoroutines -fconcepts* -fsized-deallocation -faligned-new* -fsigned-bitfields -fvisibility-* -fno-short-enums
    -fno-pack-struct -fno-short-double -fno-trapv -fno-non-call-exceptions -fno-openmp
  ].freeze

  def match?(patterns, option)
    patterns.any? { |p| p.end_with?("*") ? option.start_with?(p.chomp("*")) : option == p }
  end

  # the options this file decides: -f* and --*. The others in the link's list (-l, -L, -static, -s, ...) are the linker's.
  def verdict(option)
    return :ok unless option.start_with?("-f") || option.start_with?("--")
    return :refuse if match?(REFUSED, option)
    return :ok if match?(OK, option)

    :ignored
  end

  # the message of the first option that is refused, or nil
  def refusal(options)
    bad = options.find { |x| verdict(x) == :refuse }
    bad && "nfcxx: #{bad} is not implemented on Path B, and the program would differ without it"
  end

  def warnings(options)
    options.select { |x| verdict(x) == :ignored }.uniq.map { |x| "nfcxx: warning: unknown option #{x} ignored" }
  end
end
