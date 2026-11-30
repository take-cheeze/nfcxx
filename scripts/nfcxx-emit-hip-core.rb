# Shared byte-based HIP option filter for the Ruby entry and the mrbbc executable.
class NfcxxHipOptions
  def options(cflags)
    out = []
    cflags.each do |word|
      prefix = word.getbyte(1)
      out << word if word.getbyte(0) == 45 && (prefix == 73 || prefix == 68 || prefix == 85)
    end
    out
  end

  # The caller owns process termination; this also lets a native entry return the CLI status.
  def run(args)
    if args[0] != "plan"
      $stderr.write("usage: nfcxx-emit-hip.rb plan [CFLAG...]\n")
      return 2
    end
    # "plan" is excluded by the filter, so no argument-array copy is needed.
    options(args).each do |word|
      $stdout.write(word)
      $stdout.write("\0")
    end
    0
  end
end
