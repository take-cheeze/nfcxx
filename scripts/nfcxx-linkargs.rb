#!/usr/bin/env ruby
# nfcxx's link arguments for the EDG call, ported from the bash loop over the link's files (stage 4 of
# docs/notes/driver-port-plan.md): the -I, -l, -lcudart, -Wl and object arguments become the EDG options (eflist) and the
# user include directories (userinc), in argument order. The gcc plan (scripts/nfcxx-gcc-plan.rb) uses the same
# NfcxxLinkArgs.edg_options with its facts. tests/nfcxx-linkargs/run.sh checks the CLI against the bash loop
# (tests/nfcxx-linkargs/oracle.sh holds it verbatim).
#
#   ruby scripts/nfcxx-linkargs.rb edg COMPILE_ONLY MOVES FILE...
#       COMPILE_ONLY and MOVES are 0 or 1 (nfcxx's compile_only and moves). Standard output is one record per value,
#       each ending in a NUL byte: "e" VALUE (an eflist element), "u" VALUE (a userinc element), or "x" MESSAGE for an
#       option the link refuses (the bash prints MESSAGE on standard error and exits 2; no records follow it). A run that
#       finishes writes a final record "z" (the end marker): the bash stops with an error when it does not see one, so a
#       helper that crashes partway cannot leave partial arrays behind.
#       The CUDA home is CUDA_HOME (the environment); the CUB archive is scripts/cuda-cub.rb's output.
#
# Standard error is the command's own (the cuda-cub script's messages pass through).

require "open3"
require_relative "ecp-arg"
require_relative "driver-state"

module NfcxxLinkArgs
  module_function

  # an option the link refuses (the bash's exit 2, with the message)
  class Refused < StandardError
  end

  # the EDG options (eflist) and the user include directories (userinc) of FILES, in argument order.
  #   compile_only: a -c (the CUB archive is not added)
  #   cuda_home:    CUDA_HOME ("" when unset)
  #   dir:          ->(path) { the path is an existing directory }
  #   cub:          ->() { the CUB archive's path ("" when none); called for each -lcudart of a link }
  #   static_libs:  ->() { scripts/static-libs.rb's directory ("" when it fails); called for a static option on a link }
  #   ecp_arg:      ->(arg) { the argument as eccp receives it }
  def edg_options(files, compile_only:, cuda_home:, dir:, cub:, static_libs:, ecp_arg:)
    eflist = []
    userinc = []
    no_as_needed = false
    as_needed = false
    files.each do |f|
      case f
      when /\A-I./ then userinc << ecp_arg.call(f)
      when "-lcudart"
        # the run path of a CUDA_HOME's lib64; the CUB archive (links only); libcudart
        eflist.push("--c_to_obj_option", "-Wl,-rpath,#{cuda_home}/lib64") if !cuda_home.empty? && dir.call("#{cuda_home}/lib64")
        unless compile_only
          cub_lib = cub.call
          eflist << cub_lib unless cub_lib.empty?
        end
        eflist << "--c_to_obj_lib=cudart"
      when /\A-l./ then eflist << "--c_to_obj_lib=#{f[2..]}"
      # --no-as-needed: one for the whole link (see the bash loop's comment in nfcxx)
      when "-Wl,--no-as-needed"
        no_as_needed = true
      when /\A-Wl,--no-as-needed,/
        no_as_needed = true
        EcpArg.split_fields(f.delete_prefix("-Wl,--no-as-needed,")).each do |item|
          if item.start_with?("-l") && item.length > 2 then eflist << "--c_to_obj_lib=#{item[2..]}"
          elsif item.start_with?("-") then eflist.push("--c_to_obj_option", ecp_arg.call("-Wl,#{item}"))
          else eflist << ecp_arg.call(item)
          end
        end
      when "-Wl,--as-needed" then as_needed = true
      when /\A-Wl,(--whole-archive|--no-whole-archive|--start-group|--end-group|--as-needed|-Bstatic|-Bdynamic)(,|\z)/
        raise Refused, "nfcxx: #{f}: an order-dependent link option cannot be kept with C++ inputs (docs/notes/cxx-driver.md)"
      when /\A-Wl,/ then eflist.push("--c_to_obj_option", ecp_arg.call(f))
      # eccp does not know these, so they go to the C compiler that compiles and links. A static link takes
      # scripts/static-libs.rb's libraries in place of the system's (see there).
      when "-static", "-static-pie", "-static-libgcc", "-static-libstdc++"
        eflist.push("--c_to_obj_option", f) if f == "-static" || !compile_only
        unless compile_only
          libs = static_libs.call
          raise Refused, "nfcxx: #{f}: scripts/static-libs.rb could not prepare the static libraries" if libs.empty?

          eflist.push("--c_to_obj_option", "-L#{libs}/libstdc++") unless f == "-static-libgcc"
          eflist.push("--c_to_obj_option", "-L#{libs}/libgcc") unless f == "-static-libstdc++"
        end
      # link options without a meaning for a compile. eccp's link still names libstdc++, libgcc_s, libm and libpthread under
      # -nostdlib and -nodefaultlibs, as Path B's does.
      when "-shared-libgcc", "-no-pie", "-nostartfiles", "-nodefaultlibs", "-nostdlib", "-nolibc"
        eflist.push("--c_to_obj_option", f) unless compile_only
      else eflist << ecp_arg.call(f)
      end
    end
    if no_as_needed
      eflist.push("--c_to_obj_option", "-Wl,--no-as-needed")
    elsif as_needed
      eflist.push("--c_to_obj_option", "-Wl,--as-needed")
    end
    [eflist, userinc]
  end

  # scripts/static-libs.rb's output; "" when it fails
  def static_archives(root)
    out, status = Open3.capture2(File.join(root, "scripts", "static-libs.rb"))
    status.success? ? EcpArg.substitution(out) : ""
  rescue SystemCallError
    ""
  end

  # scripts/cuda-cub.rb's output (its trailing newlines removed, as the bash's $(...) does); "" when it fails
  def cub_archive(root)
    out, status = Open3.capture2(File.join(root, "scripts", "cuda-cub.rb"))
    status.success? ? EcpArg.substitution(out) : ""
  rescue SystemCallError
    ""
  end
end

if $PROGRAM_NAME == __FILE__
  cmd, compile_only, moves, *files = ARGV
  abort "nfcxx-linkargs: edg COMPILE_ONLY MOVES FILE... (got #{cmd.inspect})" unless cmd == "edg" && %w[0 1].include?(compile_only) && %w[0 1].include?(moves)
  root = File.expand_path("..", __dir__)
  ecp = lambda do |arg|
    EcpArg.substitution(moves == "1" ? EcpArg.ecp_arg(arg) : arg)
  end
  $stdout.binmode
  begin
    eflist, userinc = NfcxxLinkArgs.edg_options(files, compile_only: compile_only == "1", cuda_home: ENV["CUDA_HOME"].to_s,
                                                dir: ->(d) { File.directory?(d) }, cub: -> { NfcxxLinkArgs.cub_archive(root) },
                                                static_libs: -> { NfcxxLinkArgs.static_archives(root) }, ecp_arg: ecp)
    DriverState.write_groups($stdout, [["eflist", eflist], ["userinc", userinc]])
    DriverState.write_end($stdout)
  rescue NfcxxLinkArgs::Refused => e
    DriverState.write_refusal($stdout, e.message)
  end
end
