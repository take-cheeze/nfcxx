#!/usr/bin/env bash
# FLT_MAX is 3.4028235E38 in the IR, a double just above it, of which CRuby's pack("e") makes an infinity: the emitters that write a float's
# bytes round it (to_float32). Each runs under CRuby on a program with FLT_MAX and -FLT_MAX, and its output must have them and no infinity.
#   EMITTERS=DIR   the emitters of another tree (its scripts/)
cd "$(dirname "$0")/../.." || exit 1
[ -x build/pathb/cmake/bin/cpfe ] || { echo "skip: Path B is not built (scripts/setup-pathb.sh)"; exit 0; }
dir=${EMITTERS:-scripts} fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_MRB_BACKEND=ruby
# check NAME FILE FORM: the four bytes of each number in FILE. FORM: bin, or a text with the bytes as decimal numbers of lines, or in hexadecimal
check() {
  ruby -e '
    name, file, form = ARGV
    text = File.binread(file)
    text = case form
           when "hex" then text
           when "bin" then text.unpack1("H*")
           when "dec" then text.scan(/^\.long (\d+)$/).flatten.map { |b| format("%02x", b.to_i & 255) }.join
           end
    text = text.downcase.delete(" ")
    have = %w[ffff7f7f ffff7fff 0000807f 000080ff].map { |b| text.include?(b) }
    ok = have == [true, true, false, false]
    puts ok ? "ok   #{name}" : "FAIL #{name}: FLT_MAX #{have[0]}, -FLT_MAX #{have[1]}, infinity #{have[2]}, -infinity #{have[3]}"
    exit ok' "$@" || fail=1
}
emit() { local name=$1; shift; ruby scripts/mrb.rb "$dir/pathb-$name-emit.rb" "$@" 2> "$tmp/err" || { echo "FAIL $name: $(head -1 "$tmp/err")"; fail=1; return 1; }; }
cat > "$tmp/f.c" <<'C'
float g[2] = { __FLT_MAX__, -__FLT_MAX__ };
float big(void) { return __FLT_MAX__; }
float small(void) { return -__FLT_MAX__; }
C
cat > "$tmp/m.c" <<'C'
float g[2] = { __FLT_MAX__, -__FLT_MAX__ };
int main(void) { return ((unsigned char *)g)[3]; }
C
cat > "$tmp/k.cpp" <<'C'
extern "C" void *__nfcxx_sycl_closure();
struct C { float *p; };
static const float t[2] = { __FLT_MAX__, -__FLT_MAX__ };
extern "C" void __nfcxx_sycl_entry_max() { C *c = (C *)__nfcxx_sycl_closure(); c->p[0] = t[c->p[2] > 0]; c->p[1] = -__FLT_MAX__; c->p[3] = __FLT_MAX__; }
C
for f in f.c m.c k.cpp; do ruby scripts/pathb-dump.rb --freestanding --ir "$tmp/$f" > "$tmp/${f%.*}.ir" || { echo "FAIL $f: no IR"; exit 1; }; done
emit wasm "$tmp/f.ir" > "$tmp/f.wasm" && check wasm "$tmp/f.wasm" bin
emit cil "$tmp/f.ir" "$tmp/f.json" && check cil "$tmp/f.json" hex
emit eir "$tmp/m.ir" > "$tmp/m.eir" && check eir "$tmp/m.eir" dec
emit spirv --manifest="$tmp/spirv" "$tmp/k.ir" > "$tmp/k.spv" && check "spirv, in the code" "$tmp/k.spv" bin
check "spirv, its data" "$tmp/spirv" hex
emit wgsl --manifest="$tmp/wgsl" "$tmp/k.ir" > "$tmp/k.wgsl" && check "wgsl, its data" "$tmp/wgsl" hex
exit $fail
