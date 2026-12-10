#!/usr/bin/env bash
# Checks the generated Linux tables of lib/poly/nfcpoly_sys.cpp (lib/poly/nfcpoly_sys_linux_<arch>.inc):
#   1. scripts/gen-poly-linux-sys.rb run again, into a scratch directory, for each architecture whose compiler is installed: a
#      value that differs from the file in the tree is a FAIL; names that only one side has are listed (other headers, other
#      names), not a failure
#   2. the x86-64 system call numbers against the kernel's own table, arch/x86/entry/syscalls/syscall_64.tbl, of the Linux
#      version the headers say they are (fetched from GitHub; a SKIP line without it): every row of ABI common or 64 must be in
#      the generated table with the same number, and the table must have nothing else
# See docs/notes/poly.md, "System calls and the Win32 API".
cd "$(dirname "$0")/../.."
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
host=$(uname -m)
for arch in x86_64 aarch64 riscv64; do
  if [ "$arch" = "$host" ]; then cc=gcc; else cc=$arch-linux-gnu-gcc; fi
  if ! command -v $cc >/dev/null; then echo "SKIP linux-sys $arch: $cc not found (apt-get install gcc-${arch/_/-}-linux-gnu)"; continue; fi
  if ! out=$(NFCPOLY_SYS_OUT=$tmp ruby scripts/gen-poly-linux-sys.rb $arch 2>&1); then echo "FAIL linux-sys $arch (generator)"; echo "$out"; fail=1; continue; fi
  res=$(ruby -e '
    rd = ->(f) { File.read(f).scan(/\{"([^"]*)", (?:"([^"]*)", )?(-?\d+)(?:LL)?(?:, (\d+))?\}/).to_h { |a, b, c, d| [[a, b].compact.join("."), [c, d].compact.join("/")] } }
    t = rd.(ARGV[0]); n = rd.(ARGV[1])
    diff = (t.keys & n.keys).reject { |k| t[k] == n[k] }
    diff.first(20).each { |k| puts "  #{k}: tree #{t[k]}, headers #{n[k]}" }
    only_t = t.keys - n.keys; only_n = n.keys - t.keys
    puts "  only in the tree: #{only_t.first(10).join(" ")}#{only_t.size > 10 ? " ..." : ""} (#{only_t.size})" unless only_t.empty?
    puts "  only in these headers: #{only_n.first(10).join(" ")}#{only_n.size > 10 ? " ..." : ""} (#{only_n.size})" unless only_n.empty?
    puts "RESULT #{diff.size} #{(t.keys & n.keys).size}"' lib/poly/nfcpoly_sys_linux_$arch.inc $tmp/nfcpoly_sys_linux_$arch.inc)
  read -r _ ndiff nsame <<<"$(grep '^RESULT' <<<"$res")"
  if [ "$ndiff" = 0 ]; then
    echo "ok   linux-sys $arch: $nsame entries regenerated with the same values"
  else
    echo "FAIL linux-sys $arch: $ndiff of $nsame entries differ"; fail=1
  fi
  grep -v '^RESULT' <<<"$res"
done

ver=$(sed -n 's/.*Linux UAPI \([0-9.]*\)\..*/\1/p' lib/poly/nfcpoly_sys_linux_x86_64.inc)
url=https://raw.githubusercontent.com/torvalds/linux/v$ver/arch/x86/entry/syscalls/syscall_64.tbl
if curl -sfL "$url" -o "$tmp/syscall_64.tbl"; then
  res=$(ruby -e '
    tbl = File.readlines(ARGV[0]).reject { |l| l =~ /\A\s*(#|$)/ }.map(&:split).select { |r| %w[common 64].include?(r[1]) }.to_h { |r| [r[2], r[0].to_i] }
    gen = File.read(ARGV[1])[/kSysCalls\[\] = \{(.*?)\};/m, 1].scan(/\{"([^"]*)", (-?\d+)LL\}/).to_h { |a, b| [a, b.to_i] }
    bad = tbl.select { |k, v| gen[k] != v }.map { |k, v| "#{k}: kernel #{v}, table #{gen[k].inspect}" }
    extra = gen.keys - tbl.keys
    bad.first(20).each { |b| puts "  #{b}" }
    puts "  in the table, not in the kernel: #{extra.join(" ")}" unless extra.empty?
    puts "RESULT #{bad.size + extra.size} #{tbl.size}"' "$tmp/syscall_64.tbl" lib/poly/nfcpoly_sys_linux_x86_64.inc)
  read -r _ nbad nrows <<<"$(grep '^RESULT' <<<"$res")"
  if [ "$nbad" = 0 ]; then
    echo "ok   linux-sys x86_64 vs syscall_64.tbl of Linux v$ver: all $nrows system calls (ABI common and 64) agree"
  else
    echo "FAIL linux-sys x86_64 vs syscall_64.tbl of Linux v$ver: $nbad disagree"; fail=1
  fi
  grep -v '^RESULT' <<<"$res"
else
  echo "SKIP linux-sys x86_64 vs syscall_64.tbl: cannot fetch $url"
fi
exit $fail
