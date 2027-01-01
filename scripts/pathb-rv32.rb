# frozen_string_literal: true
#
# What --target=rv32, rv32i (bare-metal 32-bit RISC-V, ILP32 soft float), rv32f and rv32d (ilp32f, ilp32d) take from the toolchain, for pathb-dump.rb,
# pathb-cc.rb and nfcxx-rv32.rb.
require "open3"

module PathbRv32
  module_function

  # RV32_PREFIX, else riscv32-none-elf-, else one that may have rv32 libraries among its own (riscv64-unknown-elf-, xPack's
  # riscv-none-elf-)
  def prefix
    given = ENV["RV32_PREFIX"].to_s
    return given unless given.empty?

    found = %w[riscv32-none-elf- riscv32-unknown-elf- riscv64-unknown-elf- riscv-none-elf-].find do |p|
      ENV["PATH"].to_s.split(File::PATH_SEPARATOR).any? { |d| File.executable?(File.join(d, "#{p}gcc")) }
    end
    found || "riscv32-none-elf-"
  end

  TARGETS = %w[rv32 rv32i rv32f rv32d].freeze

  # NFCXX_RV32_MARCH: the driver's -march, which has the letters that the target needs, and perhaps more (A, C)
  def march(target)
    given = ENV["NFCXX_RV32_MARCH"].to_s
    return given unless given.empty?

    { "rv32i" => "rv32i", "rv32f" => "rv32imafc", "rv32d" => "rv32imafdc" }.fetch(target, "rv32im")
  end

  def abi(target) = { "rv32f" => "ilp32f", "rv32d" => "ilp32d" }.fetch(target, "ilp32")

  # The front end takes linux_riscv32 for a Linux target with its host's types: this header, which it reads first, puts the
  # compiler's own predefined macros in their place (int32_t is long there, and __linux__ is not defined).
  def macros(flags, lang)
    out, err, st = Open3.capture3("#{prefix}gcc", *flags, "-dM", "-E", "-x", lang, "-", stdin_data: "")
    abort "pathb: #{prefix}gcc: #{err}" unless st.success?
    # what belongs to the compiler itself, the front end keeps
    own = /\A__(cplusplus|STDC|GNUC|GNUG|GXX|VERSION|cpp_|has_|OPTIMIZE|NO_INLINE|DATE|TIME|FILE|LINE|EXCEPTIONS|DEPRECATED|BASE_FILE|COUNTER|INCLUDE_LEVEL|TIMESTAMP|GNUC_STDC)/
    text = +""
    %w[__linux__ __linux linux __unix__ __unix unix __gnu_linux__ __STDCPP_BFLOAT16_T__ __STDCPP_FLOAT16_T__ __STDCPP_FLOAT128_T__].each { |m| text << "#undef #{m}\n" }
    out.each_line do |l|
      name = l[/\A#define (\w+)/, 1]
      next unless name&.start_with?("__") && !name.match?(own)

      text << "#undef #{name}\n" << l
    end
    text
  end
end
