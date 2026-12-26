# A compile cache for the driver's Ruby (the idea of bootsnap's, in a few lines): a file that a Ruby process requires or loads is
# compiled once, its instruction sequence is kept in build/rb-iseq-cache, and the next process loads that binary instead of
# parsing the source again. A compile runs a dozen Ruby processes, and parsing what they require (about 8000 lines for
# pathb-ssa-build, sixty-odd files for the driver itself) was a large part of a small compile; a cached file loads in about a
# quarter of the time.
#
# scripts/nfcxx.rb and scripts/nfcc.rb require this file first, and their Ruby children load it through RUBYOPT (-r, the
# RUBYOPT entry below; not for a checkout whose path has a space, which RUBYOPT cannot carry). An entry is named after the
# file's path and the Ruby that compiles it (its version, revision, platform and compile options), and it holds a digest of the
# source it was compiled from, so an entry serves exactly those bytes: an edited file is compiled again and its entry replaced.
# A file whose compile prints a warning is not cached (the warning then appears on every run, as before). Any failure (no
# cache directory, a read-only checkout, a truncated entry) falls back to Ruby's own compile, as does a run under Coverage
# (cached code would not be measured). The main script of a process (ruby FILE) is compiled by Ruby as before.
# NFCXX_ISEQ_CACHE=0 turns the cache off; NFCXX_ISEQ_CACHE_DIR names another directory.

module NfcxxIseqCacheOpt
  # the RUBYOPT entry that loads this file in a child Ruby, or nil when the cache is off or the path cannot be given there
  RUBYOPT = if ENV["NFCXX_ISEQ_CACHE"] != "0" && !File.expand_path(__FILE__).match?(/\s/) && defined?(RubyVM::InstructionSequence)
              "-r#{File.expand_path(__FILE__)}"
            end

  # The RUBYOPT entry that has a child read text as UTF-8: in the C locale (a build sandbox) it is US-ASCII, and the IR of a
  # program with an identifier such as `größe` was refused. None when OPTIONS name an encoding, which Ruby takes once only.
  def self.encoding(options) = options.to_s.split.any? { |o| o.match?(/\A-(?:-e.*encoding|E|U|K)/) } ? [] : ["-EUTF-8"]
end

if NfcxxIseqCacheOpt::RUBYOPT && RubyVM::InstructionSequence.respond_to?(:load_from_binary) &&
   RubyVM::InstructionSequence.method_defined?(:to_binary) && !RubyVM::InstructionSequence.respond_to?(:load_iseq)
  require "digest/sha1"
  require "stringio"

  module NfcxxIseqCache
    DIR = if ENV["NFCXX_ISEQ_CACHE_DIR"].to_s.empty?
            File.expand_path("../build/rb-iseq-cache", __dir__)
          else
            ENV["NFCXX_ISEQ_CACHE_DIR"]
          end
    # the Ruby that compiles: another version, build or set of compile options names other entries
    RUBY_TAG = [RUBY_VERSION, RUBY_REVISION.to_s, RUBY_PLATFORM,
                RubyVM::InstructionSequence.compile_option.sort_by { |k, _| k.to_s }.inspect].join("\0")
    MAGIC = "nfcxx-iseq 1\n".b

    module_function

    # the instruction sequence of PATH: the entry's when it was compiled from these bytes, else a fresh compile (then kept); nil
    # leaves the compile to Ruby
    def load(path)
      return nil if defined?(Coverage) && Coverage.respond_to?(:running?) && Coverage.running?

      head = MAGIC + Digest::SHA1.digest(File.binread(path))
      entry = File.join(DIR, Digest::SHA1.hexdigest("#{RUBY_TAG}\0#{path}"))
      cached = begin
        File.binread(entry)
      rescue SystemCallError
        nil
      end
      if cached&.start_with?(head)
        begin
          return RubyVM::InstructionSequence.load_from_binary(cached.byteslice(head.bytesize..))
        rescue StandardError
          nil
        end
      end
      compile_and_store(path, entry, head)
    rescue StandardError
      nil
    end

    # compiles PATH and keeps it unless the compile printed a warning (which then goes to $stderr as Ruby's compile prints it).
    # A syntax error leaves the compile, and its message, to Ruby.
    def compile_and_store(path, entry, head)
      err = $stderr
      warnings = StringIO.new
      $stderr = warnings
      iseq = begin
        RubyVM::InstructionSequence.compile_file(path)
      rescue ScriptError
        return nil
      ensure
        $stderr = err
      end
      if warnings.string.empty?
        store(entry, head + iseq.to_binary)
      else
        err.write(warnings.string)
      end
      iseq
    end

    # writes ENTRY whole (a temporary file renamed into place, so a concurrent reader sees the old entry or the new one); the
    # cache directory is made only inside an existing build/ (a checkout that has no build/ is left as it is, uncached)
    def store(entry, data)
      unless File.directory?(DIR)
        return unless File.directory?(File.dirname(DIR))
        Dir.mkdir(DIR)
      end
      tmp = "#{entry}.#{Process.pid}.tmp"
      File.binwrite(tmp, data)
      File.rename(tmp, entry)
    rescue StandardError
      begin
        File.unlink(tmp) if tmp
      rescue SystemCallError
        nil
      end
    end
  end

  class RubyVM::InstructionSequence
    def self.load_iseq(path)
      NfcxxIseqCache.load(path)
    end
  end
end
