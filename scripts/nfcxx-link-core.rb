# NfcxxLink, the steps of scripts/nfcxx-link.rb (see there): shared by the Ruby script and its compiled helper
# (scripts/nfcxx-link-main.rb, built by ruby scripts/setup-mrbbc-scripts.rb --script=nfcxx-link).

require "fileutils"
require "open3"

module NfcxxLink
  module_function

  # rm -f PATH: nothing to do when PATH does not exist (a dangling symbolic link is removed); a directory is not removed.
  # A name that starts with - is an option to rm (the bash passes the name without --). rm's option parsing decides what
  # happens and what it says (--name=value, the long options that take an argument, the first bad letter), so rm itself
  # runs for such a name: the same words, the same status.
  def rm_f(path)
    if path.start_with?("-")
      system("rm", "-f", path)
      return $?.exitstatus || 1
    end
    return 0 unless File.exist?(path) || File.symlink?(path)
    if File.directory?(path) && !File.symlink?(path)
      $stderr.puts "rm: cannot remove '#{path}': Is a directory"
      return 1
    end
    File.unlink(path)
    0
  rescue SystemCallError => e
    $stderr.puts "rm: cannot remove '#{path}': #{errno_text(e)}"
    1
  end

  # the strerror text of an Errno error, as rm prints it: the message without the " @ FUNCTION - PATH" that Ruby adds (what
  # SystemCallError.new(nil, e.errno).message gives, without Errno#errno, which the compiled helper does not have)
  def errno_text(e)
    message = e.message
    message[0, message.index(" @ ") || message.index(" - ") || message.size]
  end

  # the bash for loop of link_records_rm under nfcxx's set -e: a failing rm ends the loop and the step with its status
  def records_rm(files)
    files.each do |f|
      next unless f.end_with?(".o")
      status = rm_f("#{f.delete_suffix(".o")}.ii")
      return status unless status == 0
    end
    0
  end

  # rm -rf PATH (the removal of eccp_cleanup); the root directory is refused, as rm refuses it. (Not named rm_rf: the compiled
  # helper would then send FileUtils.rm_rf to this method, as mrbbc sends a name the program defines to the program.)
  def remove_tree(path)
    if path == "/"
      $stderr.puts "rm: it is dangerous to operate recursively on '/'"
      return 1
    end
    FileUtils.rm_rf(path)
    0
  end

  # eccp_cleanup's removals: the status is the last rm's (the bash's trap returns its own status, not this one)
  def cleanup(keep, eccp_dir, cudatmp, ctmp)
    status = 0
    status = remove_tree(eccp_dir) if !eccp_dir.empty? && keep == "0"
    status = remove_tree(cudatmp) unless cudatmp.empty?
    status = remove_tree(ctmp) unless ctmp.empty?
    status
  end

  # nfcxx's compile_clean, before a -c compile: for each source, rm -f <stem>.ii <stem>.ti, where the stem is the name without
  # its last extension (the bash ${b%.*}), except that the first source takes the stem of -o when -o has a dot. rm runs with
  # both names, as the bash does, so an option-like name is rm's to read and a directory is rm's to report. The first rm
  # that fails ends the step with its status (nfcxx runs under set -e).
  def compile_clean(out, srcs)
    first = true
    srcs.each do |s|
      # basename is the command the bash runs: a name that starts with - is an option to it (its message and status)
      if s.start_with?("-")
        name, st = Open3.capture2("basename", s)
        return st.exitstatus || 1 unless st.success?
        name = name.chomp
      else
        name = File.basename(s)
      end
      stem = name.sub(/\.[^.]*\z/, "")
      stem = out.sub(/\.[^.]*\z/, "") if first && out.include?(".")
      first = false
      next if system("rm", "-f", "#{stem}.ii", "#{stem}.ti")
      return $?.exitstatus || 1
    end
    0
  end

  # the command line ARGV: the step's exit status. A usage error is abort's message on standard error and status 1.
  def main(argv)
    cmd = argv[0]
    rest = argv[1..] || []
    case cmd
    when "records-rm"
      rest.shift if rest.first == "--"
      records_rm(rest)
    when "cleanup"
      return usage("nfcxx-link: cleanup takes KEEP ECCP_DIR CUDATMP CTMP") unless rest.length == 4
      cleanup(rest[0], rest[1], rest[2], rest[3])
    when "compile-clean"
      return usage("nfcxx-link: compile-clean takes OUT and the sources") if rest.empty?
      compile_clean(rest[0], rest[1..])
    else
      # Commands are ASCII. Quote unknown argv bytes consistently across runtimes.
      usage("nfcxx-link: records-rm, cleanup or compile-clean (got #{cmd.nil? ? "nil" : cmd.b.inspect})")
    end
  end

  def usage(message)
    $stderr.write(message + "\n")
    1
  end
end
