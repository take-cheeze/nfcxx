#!/usr/bin/env ruby
# Generate lib/poly/nfcpoly_sys_linux_<arch>.inc, the tables of lib/poly/nfcpoly_sys.cpp on Linux (syscall_nr, sys_const,
# sys_sizeof, sys_offsetof), from the target's own headers: the kernel's UAPI headers (<asm/unistd.h>: the __NR_ numbers libc
# itself uses) and glibc's, as the target's C compiler sees them. Nothing is typed in by hand but the lists below of which
# headers and structures to read. Values are not computed here and the program is not run: every value is an initializer of
# one array in a section of its own, compiled by the target's compiler (a cross compiler for another architecture) and read
# back from the object with objcopy, so a value is what that compiler makes of the expression.
#   scripts/gen-poly-linux-sys.rb [ARCH ...]     default: x86_64 aarch64 riscv64
#   CC_<arch>=...  the compiler for ARCH (default: gcc for the host's architecture, else <arch>-linux-gnu-gcc), OBJCOPY_<arch> likewise
# Which macros become constants: every object-like macro of the headers below whose name is upper case and that is an integer
# constant expression (checked by the compiler: a file-scope array bound, (M) ? 1 : 1, must be one). Strings, floats,
# pointers (MAP_FAILED, SIG_IGN) and macros that expand to types or statements are left out. See docs/notes/poly.md,
# "System calls and the Win32 API"; tests/poly/linux-sys-check.sh compares a fresh run with the files in the tree.
require "open3"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)
HEADERS = %w[
  errno.h fcntl.h unistd.h sys/syscall.h sys/types.h sys/stat.h sys/statfs.h sys/mman.h sys/socket.h netinet/in.h netinet/tcp.h
  netinet/udp.h sys/un.h sys/epoll.h sys/eventfd.h sys/timerfd.h sys/signalfd.h sys/inotify.h sys/fanotify.h sys/ioctl.h
  termios.h signal.h sys/wait.h sys/resource.h sys/prctl.h sched.h time.h poll.h sys/random.h sys/uio.h sys/mount.h
  sys/xattr.h sys/file.h sys/sendfile.h sys/ptrace.h sys/reboot.h sys/personality.h sys/time.h sys/utsname.h sys/sysinfo.h dirent.h limits.h
  linux/version.h linux/version.h linux/futex.h linux/memfd.h linux/openat2.h linux/close_range.h linux/sched.h linux/stat.h
]
# struct NAME and the fields whose offsets are wanted; the whole size is always given
STRUCTS = {
  "stat" => %w[st_dev st_ino st_mode st_nlink st_uid st_gid st_rdev st_size st_blksize st_blocks st_atim st_mtim st_ctim],
  "statx" => %w[stx_mask stx_blksize stx_attributes stx_nlink stx_uid stx_gid stx_mode stx_ino stx_size stx_blocks stx_atime stx_btime stx_ctime stx_mtime],
  "statx_timestamp" => %w[tv_sec tv_nsec],
  "timespec" => %w[tv_sec tv_nsec],
  "timeval" => %w[tv_sec tv_usec],
  "itimerspec" => %w[it_interval it_value],
  "iovec" => %w[iov_base iov_len],
  "msghdr" => %w[msg_name msg_namelen msg_iov msg_iovlen msg_control msg_controllen msg_flags],
  "cmsghdr" => %w[cmsg_len cmsg_level cmsg_type],
  "sockaddr" => %w[sa_family sa_data],
  "sockaddr_in" => %w[sin_family sin_port sin_addr],
  "sockaddr_in6" => %w[sin6_family sin6_port sin6_flowinfo sin6_addr sin6_scope_id],
  "sockaddr_un" => %w[sun_family sun_path],
  "sockaddr_storage" => %w[ss_family],
  "epoll_event" => %w[events data],
  "pollfd" => %w[fd events revents],
  "rlimit" => %w[rlim_cur rlim_max],
  "rusage" => %w[ru_utime ru_stime ru_maxrss],
  "utsname" => %w[sysname nodename release version machine],
  "winsize" => %w[ws_row ws_col ws_xpixel ws_ypixel],
  "termios" => %w[c_iflag c_oflag c_cflag c_lflag c_line c_cc],
  "sysinfo" => %w[uptime loads totalram freeram sharedram bufferram totalswap freeswap procs totalhigh freehigh mem_unit],
  "open_how" => %w[flags mode resolve],
  "inotify_event" => %w[wd mask cookie len name],
  "signalfd_siginfo" => %w[ssi_signo ssi_errno ssi_code ssi_pid ssi_uid ssi_fd],
  "linux_dirent64" => %w[d_ino d_off d_reclen d_type d_name],
  "flock" => %w[l_type l_whence l_start l_len l_pid],
  "clone_args" => %w[flags pidfd child_tid parent_tid exit_signal stack stack_size tls],
}
# Not a struct of any header: the record getdents64 fills (the kernel's struct linux_dirent64, include/linux/dirent.h)
EXTRA_DECLS = <<~C
  struct linux_dirent64 { unsigned long long d_ino; long long d_off; unsigned short d_reclen; unsigned char d_type; char d_name[]; };
C
NAME_RE = /\A[A-Z][A-Z0-9_]*\z/

def host_arch = `uname -m`.strip

def tool(arch, what)
  env = ENV["#{what == "gcc" ? "CC" : what.upcase}_#{arch}"]
  return env if env && !env.empty?
  arch == host_arch ? what : "#{arch}-linux-gnu-#{what}"
end

def sh(*cmd, input: nil)
  out, err, st = Open3.capture3(*cmd, stdin_data: input.to_s)
  [out, err, st.success?]
end

def prelude
  "#define _GNU_SOURCE 1\n" + HEADERS.map { |h| "#include <#{h}>\n" }.join + EXTRA_DECLS
end

# The object-like macros the headers define: name => body
def macros(cc)
  out, err, ok = sh(cc, "-dM", "-E", "-x", "c", "-", input: prelude)
  abort "gen-poly-linux-sys: #{cc} -dM -E failed:\n#{err}" unless ok
  out.lines.each_with_object({}) do |l, h|
    next unless (m = l.match(/\A#define ([A-Za-z_][A-Za-z0-9_]*) (.*)\n?\z/))  # not "NAME(" : function-like
    h[m[1]] = m[2]
  end
end

# The probe lines that compile: each line is one declaration; a line the compiler reports an error on is dropped, until none
# does. Then each dropped line is tried again alone in batches with a good line between them, so that an error that spilled over
# from a neighbour (none was seen, but a parser may resynchronize late) costs nothing.
def compiling(cc, dir, lines)
  keep = lines.each_index.to_a
  dropped = []
  10.times do
    src = prelude + keep.map { |i| lines[i] + "\n" }.join
    path = File.join(dir, "probe.c")
    File.write(path, src)
    _, err, ok = sh(cc, "-fsyntax-only", "-w", "-std=gnu11", path)
    break if ok
    base = prelude.lines.size
    bad = err.scan(/probe\.c:(\d+):\d+: error/).map { |(n)| n.to_i - base - 1 }.select { |k| k >= 0 && k < keep.size }.uniq
    abort "gen-poly-linux-sys: probe failed outside the probe lines:\n#{err[0, 2000]}" if bad.empty?
    bad.each { |k| dropped << keep[k] }
    keep = keep.each_with_index.reject { |_, k| bad.include?(k) }.map(&:first)
  end
  # second chance for the dropped lines, each separated from the next
  unless dropped.empty?
    src = prelude + dropped.map { |i| "#{lines[i]}\ntypedef int nfc_sep_#{i};\n" }.join
    path = File.join(dir, "probe2.c")
    File.write(path, src)
    _, err, _ = sh(cc, "-fsyntax-only", "-w", "-std=gnu11", path)
    base = prelude.lines.size
    badl = err.scan(/probe2\.c:(\d+):\d+: error/).map { |(n)| (n.to_i - base - 1) / 2 }.uniq
    dropped.each_with_index { |i, k| keep << i unless badl.include?(k) }
  end
  keep.sort
end

# Evaluates C expressions (long long) with the target's compiler; returns the values in order.
def values(cc, objcopy, dir, exprs)
  src = prelude + "__attribute__((section(\".nfcvals\"), used)) const long long nfc_v[] = {\n" +
        exprs.map { |e| "  (long long)(#{e}),\n" }.join + "};\n"
  File.write(File.join(dir, "vals.c"), src)
  _, err, ok = sh(cc, "-c", "-w", "-O0", "-std=gnu11", File.join(dir, "vals.c"), "-o", File.join(dir, "vals.o"))
  abort "gen-poly-linux-sys: values did not compile:\n#{err[0, 3000]}" unless ok
  _, err, ok = sh(objcopy, "-O", "binary", "--only-section=.nfcvals", File.join(dir, "vals.o"), File.join(dir, "vals.bin"))
  abort "gen-poly-linux-sys: #{objcopy}: #{err}" unless ok
  bin = File.binread(File.join(dir, "vals.bin"))
  abort "gen-poly-linux-sys: #{bin.size} bytes of values for #{exprs.size} expressions" unless bin.size == 8 * exprs.size
  bin.unpack("q<*")  # every target here is little-endian; checked below
end

def generate(arch)
  cc = tool(arch, "gcc")
  objcopy = tool(arch, "objcopy")
  [cc, objcopy].each { |t| abort "gen-poly-linux-sys: #{t} not found" unless system("command -v #{t} >/dev/null 2>&1") }
  Dir.mktmpdir do |dir|
    defs = macros(cc)
    _, _, ok = sh(cc, "-E", "-x", "c", "-", input: "#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__\n#error\n#endif\n")
    abort "gen-poly-linux-sys: #{arch} is not little-endian" unless ok
    nr = defs.keys.grep(/\A__NR_[a-z0-9_]+\z/).reject { |n| %w[__NR_syscalls __NR_arch_specific_syscall].include?(n) }
    consts = defs.keys.grep(NAME_RE).reject { |n| n.start_with?("SYS_") }  # SYS_x is __NR_x under another name
    cands = (nr + consts).sort
    lines = cands.each_with_index.map { |n, i| "typedef char nfc_c#{i}[(#{n}) ? 1 : 1];" }
    ok_idx = compiling(cc, dir, lines)
    names = ok_idx.map { |i| cands[i] }
    # layouts: the size of each struct, the offset and size of each field that exists
    fl = []
    STRUCTS.each do |s, fields|
      fl << [s, "", "0", "sizeof(struct #{s})"]
      fields.each { |f| fl << [s, f, "__builtin_offsetof(struct #{s}, #{f})", "sizeof(((struct #{s} *)0)->#{f})"] }
    end
    fl_lines = fl.each_with_index.map { |(_, _, e, _), i| "typedef char nfc_l#{i}[(#{e}) ? 1 : 1];" }
    fl_ok = compiling(cc, dir, fl_lines).map { |i| fl[i] }
    missing = fl - fl_ok
    abort "gen-poly-linux-sys: #{arch}: no struct #{missing.map { |s, f| f.empty? ? s : "#{s}.#{f}" }.join(", ")}" unless missing.empty?
    # the size of a flexible array member (inotify_event.name) is not a constant: 0
    sz_lines = fl_ok.each_with_index.map { |(_, _, _, z), i| "typedef char nfc_z#{i}[(#{z || 0}) ? 1 : 1];" }
    sz_ok = compiling(cc, dir, sz_lines)
    fl_ok = fl_ok.each_with_index.map { |(s, f, e, z), i| [s, f, e, sz_ok.include?(i) ? z : nil] }
    exprs = names + fl_ok.flat_map { |(_, _, e, z)| [e, z || "0"] } +
            %w[__GLIBC__ __GLIBC_MINOR__ LINUX_VERSION_CODE]
    vals = values(cc, objcopy, dir, exprs)
    v = names.each_with_index.to_h { |n, i| [n, vals[i]] }
    lay = fl_ok.each_with_index.map { |(s, f), i| [s, f, vals[names.size + 2 * i], vals[names.size + 2 * i + 1]] }
    glibc = vals[-3, 2].join(".")
    lv = vals[-1]
    kver = "#{lv >> 16}.#{(lv >> 8) & 255}"
    ccver = sh(cc, "--version")[0].lines.first.strip
    calls = names.grep(/\A__NR_/).map { |n| [n.delete_prefix("__NR_"), v[n]] }.sort
    cs = (names - names.grep(/\A__NR_/)).map { |n| [n, v[n]] }.sort
    out = +""
    out << "// Generated by scripts/gen-poly-linux-sys.rb for #{arch}: do not edit. The tables of lib/poly/nfcpoly_sys.cpp.\n"
    out << "// From the headers of #{ccver}: glibc #{glibc}, Linux UAPI #{kver}.\n"
    out << "// #{calls.size} system calls (__NR_), #{cs.size} constants, #{STRUCTS.size} structures.\n"
    out << "static const SysName kSysCalls[] = {\n" << calls.map { |n, x| "    {\"#{n}\", #{x}LL},\n" }.join << "};\n"
    out << "static const SysName kSysConsts[] = {\n" << cs.map { |n, x| "    {\"#{n}\", #{x}LL},\n" }.join << "};\n"
    out << "static const SysField kSysFields[] = {\n" << lay.sort.map { |s, f, o, z| "    {\"#{s}\", \"#{f}\", #{o}, #{z}},\n" }.join << "};\n"
    path = File.join(ROOT, "lib/poly/nfcpoly_sys_linux_#{arch}.inc")
    path = File.join(ENV["NFCPOLY_SYS_OUT"], File.basename(path)) if ENV["NFCPOLY_SYS_OUT"]
    File.write(path, out)
    puts "#{File.basename(path)}: #{calls.size} system calls, #{cs.size} constants, #{lay.size} layout entries (#{ccver}; glibc #{glibc}, UAPI #{kver}; #{cands.size - names.size} macros were not integer constants)"
  end
end

(ARGV.empty? ? %w[x86_64 aarch64 riscv64] : ARGV).each { |a| generate(a) }
