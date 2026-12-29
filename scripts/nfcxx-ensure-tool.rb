#!/usr/bin/env ruby
# nfcxx's ensure_tool (the driver's build of a repo C++ tool on first use, docs/notes/driver-body-port.md): OUT is built by ninja in
# DIR when it is missing, or older than a source file of DIR (the top-level .c, .cpp, .h, .hpp, .inc, .mm and .rb files). The driver runs
# in parallel (one process per source file), so the build is serialized by the lock directory OUT.lock: the first run builds, the
# others wait and find OUT (a wait of 3000 polls of 0.2 s is an error that names the lock). ninja's output goes to standard error;
# a failed build gives its status. tests/driver-ensure-tool/run.sh checks the port against goldens recorded from the bash function.
#
#   ruby scripts/nfcxx-ensure-tool.rb DIR OUT      status 0, or the build's status, 1 when the lock is stuck
#
# The compiled helper (nfcxx-ensure-tool-main.rb, scripts/nfcxx-mrbbc.rb) runs the same NfcxxEnsureTool.main.

module NfcxxEnsureTool
  module_function

  # find -maxdepth 1 -type f -name '*.c' (and the other extensions), as File.fnmatch? matched them: the name ends with the
  # extension and does not start with a dot (a wildcard does not match a leading dot)
  EXTENSIONS = %w[.c .cpp .h .hpp .inc .mm .rb].freeze
  POLLS = 3000

  # tool_fresh: OUT is an executable file, and no source of DIR is newer than it
  def fresh?(dir, out)
    return false unless File.file?(out) && File.executable?(out)

    mtime = File.mtime(out)
    sources(dir).none? { |path| File.mtime(path) > mtime }
  end

  def sources(dir)
    Dir.children(dir).select { |n| source_name?(n) }.map { |n| File.join(dir, n) }.select { |p| File.file?(p) }
  rescue SystemCallError
    []
  end

  def source_name?(name)
    !name.start_with?(".") && EXTENSIONS.any? { |ext| name.end_with?(ext) }
  end

  def cxx
    value = ENV["NFCXX_CXX"]
    value.nil? || value.empty? ? "g++" : value
  end

  def ensure_tool(dir, out)
    return 0 if fresh?(dir, out)

    require "fileutils"
    begin
      FileUtils.mkdir_p(File.dirname(out))
    rescue SystemCallError
      nil   # reported below
    end
    lock = "#{out}.lock"
    waited = 0
    until (locked = mkdir_lock(lock))
      if locked.nil?
        warn "nfcxx: #{out} is missing or older than #{dir}, and it cannot be built: #{File.dirname(out)} cannot be written"
        return 1
      end
      return 0 if fresh?(dir, out)

      sleep 0.2
      waited += 1
      next if waited < POLLS

      warn "nfcxx: #{lock} is stuck (remove it if no build is running)"
      return 1
    end
    begin
      return 0 if fresh?(dir, out)

      _, status = Process.wait2(Process.spawn({ "CXX" => cxx }, "ninja", "-C", dir, err: $stderr, out: $stderr))
      status.success? ? 0 : (status.exitstatus || 1)
    rescue SystemCallError
      127
    ensure
      Dir.rmdir(lock)
    end
  end

  # true: made; false: another run has it; nil: the directory cannot be written
  def mkdir_lock(lock)
    Dir.mkdir(lock)
    true
  rescue Errno::EEXIST
    false
  rescue SystemCallError
    nil
  end

  # the command line: DIR OUT; the status
  def main(argv)
    unless argv.size == 2
      $stderr.write("nfcxx-ensure-tool: DIR OUT\n")
      return 1
    end
    ensure_tool(argv[0], argv[1])
  end
end

exit NfcxxEnsureTool.main(ARGV) if $PROGRAM_NAME == __FILE__
