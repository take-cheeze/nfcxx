# frozen_string_literal: true
#
# What --target=rv32 and rv32i (bare-metal 32-bit RISC-V, ILP32 soft float) take from the toolchain, for pathb-dump.rb,
# pathb-cc.rb and nfcxx-rv32.rb.
require "open3"

module PathbRv32
  module_function

  # RV32_PREFIX, else riscv32-none-elf-, else riscv64-unknown-elf- (which may have rv32 libraries among its own)
  def prefix
    given = ENV["RV32_PREFIX"].to_s
    return given unless given.empty?

    found = %w[riscv32-none-elf- riscv32-unknown-elf- riscv64-unknown-elf-].find do |p|
      ENV["PATH"].to_s.split(File::PATH_SEPARATOR).any? { |d| File.executable?(File.join(d, "#{p}gcc")) }
    end
    found || "riscv32-none-elf-"
  end

  def march(target) = target == "rv32i" ? "rv32i" : "rv32im"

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
