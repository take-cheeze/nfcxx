#!/usr/bin/env bash
# scripts/veryl-dsp-registers.rb: which flip-flops behind a multiplier it takes into the DSP block, and which it has to leave.
# Skips unless scripts/setup-veryl.rb has run.
set -euo pipefail
root=$(cd "$(dirname "$0")/../../.." && pwd)
yosys=$root/build/veryl/venv/bin/yowasp-yosys
[ -x "$yosys" ] || { echo "skip: run scripts/setup-veryl.rb first"; exit 0; }
tmp=$(mktemp -d "$root/build/dsp-registers.XXXXXX") # where yowasp's Yosys may look
trap 'rm -rf "$tmp"' EXIT
status=0
# check NAME MULTIPLIERS MODE BODY: how many multipliers of the module get their register, and the kind of its reset
check() {
  local name=$1 want=$2 mode=$3
  cat >"$tmp/$name.v" <<EOF
module top (input clk, input rst, input en, input en2, input signed [15:0] a, input signed [15:0] b, output reg signed [31:0] q, output signed [31:0] other);
$4
endmodule
EOF
  (cd "$tmp" && "$yosys" -q -p "read_verilog $name.v; synth_gowin -noiopads -top top; write_json $name.json") >"$tmp/log" 2>&1 || { cat "$tmp/log"; exit 1; }
  ruby "$root/scripts/veryl-dsp-registers.rb" "$tmp/$name.json" >/dev/null
  ruby -rjson -e '
    cells = JSON.parse(File.read(ARGV[0]))["modules"]["top"]["cells"].values
    dsp = cells.select { |c| c["type"] =~ /\AMULT/ }
    taken = dsp.select { |c| c["parameters"]["OUT_REG"] == "1" }
    behind = cells.count { |c| c["type"] =~ /\ADFF/ }
    modes = taken.map { |c| c["parameters"]["MULT_RESET_MODE"] }.uniq
    drivers = cells.flat_map { |c| c["connections"].flat_map { |p, b| c["port_directions"][p] == "output" ? b.select { |x| x.is_a?(Integer) } : [] } }
    ok = dsp.size == 1 && taken.size == ARGV[1].to_i && (taken.empty? ? behind >= 32 : behind.zero? && modes == [ARGV[2]]) && drivers.uniq.size == drivers.size
    puts "#{ok ? "ok" : "FAIL"}: #{ARGV[3]}: #{taken.size} of #{dsp.size} multipliers, #{behind} flip-flops left#{", reset #{modes.join}" unless taken.empty?}"
    exit ok' "$tmp/$name.json" "$want" "$mode" "$name" || status=1
}
check async 1 ASYNC 'always @(posedge clk or posedge rst) if (rst) q <= 0; else if (en) q <= a * b; assign other = 0;'
check sync 1 SYNC 'always @(posedge clk) if (rst) q <= 0; else if (en) q <= a * b; assign other = 0;'
check plain 1 SYNC 'always @(posedge clk) q <= a * b; assign other = 0;'
check used-twice 0 - 'wire signed [31:0] p = a * b; always @(posedge clk) q <= p; assign other = p;'
check two-enables 0 - 'wire signed [31:0] p = a * b; always @(posedge clk) begin if (en) q[15:0] <= p[15:0]; if (en2) q[31:16] <= p[31:16]; end assign other = 0;'
check falling 0 - 'always @(negedge clk) q <= a * b; assign other = 0;'
check to-one 0 - 'always @(posedge clk or posedge rst) if (rst) q <= -1; else q <= a * b; assign other = 0;'
check begins-as-one 0 - 'initial q = -1; always @(posedge clk) q <= a * b; assign other = 0;'
exit $status
