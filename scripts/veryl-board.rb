#!/usr/bin/env ruby
# Wrap a kernel of scripts/pathb-veryl-emit.rb for the Tang Nano 20K (docs/notes/veryl-hls.md): the generated top level puts
# a synchronous RAM on each memory port and a UART command interface in front of them. OUTDIR becomes a Veryl project for
# scripts/veryl-build.rb OUTDIR board_Top.
#   scripts/veryl-board.rb [--baud=N] [--mhz=N] KERNEL.veryl OUTDIR
# --mhz runs all of it from the PLL instead of the 27 MHz oscillator; give veryl-build.rb the same --mhz.
#
# Commands from the host. An element is what a memory port reads at once: a row of --lanes. Elements are little endian, in the fewest bytes that hold them; COUNT is 16 bits.
#   P                    answers K
#   W PORT COUNT data    writes COUNT elements from address 0. PORT counts the memory ports in the module's order
#   R PORT COUNT         answers with COUNT elements from address 0
#   S INDEX value        sets a scalar input. INDEX counts them in the module's order
#   G                    runs the kernel. Answers a status byte (1 done, 2 o_error, 3 stopped by a byte sent meanwhile), the
#                        cycles in 4 bytes and, if the kernel has one, the result
# A command left unfinished for about 0.2 s is dropped.
require "fileutils"

OSCILLATOR = 27
baud = 1_000_000
mhz = OSCILLATOR
files = ARGV.reject do |arg|
  case arg
  when /\A--baud=(\d+)\z/ then baud = $1.to_i
  when /\A--mhz=(\d+)\z/ then mhz = $1.to_i
  end
end
abort "usage: scripts/veryl-board.rb [--baud=N] [--mhz=N] KERNEL.veryl OUTDIR" unless files.size == 2 && files.none? { |f| f.start_with?("-") }
kernel, outdir = files
clock = mhz * 1_000_000
divisor = (clock / baud.to_f).round
abort "veryl-board: #{baud} baud is not within 2% of a divisor of #{clock} Hz" if
  divisor < 4 || divisor > 65_535 || (clock / divisor.to_f / baud - 1).abs > 0.02

# The PLL gives 27 MHz * (fbdiv + 1) / (idiv + 1), from an oscillator at odiv times that, which must be in 500..1250 MHz.
pll = nil
if mhz != OSCILLATOR
  idiv = (0..8).find { |i| (mhz * (i + 1) % OSCILLATOR).zero? && mhz * (i + 1) / OSCILLATOR <= 64 }
  odiv = [2, 4, 8, 16, 32, 48, 64].find { |o| (500..1250).cover?(mhz * o) }
  abort "veryl-board: the PLL does not make #{mhz} MHz of #{OSCILLATOR}" unless idiv && odiv
  pll = { idiv: idiv, fbdiv: mhz * (idiv + 1) / OSCILLATOR - 1, odiv: odiv }
end
idle_bits = (clock * 0.12).to_i.bit_length

text = File.read(kernel)
name, header = text.match(/^module (\w+) \(\n(.*?)^\) \{/m)&.captures
abort "veryl-board: no module in #{kernel}" unless name
ports = header.scan(/^\s*(\w+)\s*:\s*(input|output)\s+(\w+)(?:<(\d+)>)?,/).map { |n, dir, type, w| [n, dir, type, (w || 1).to_i] }
width = ports.to_h { |n, _, _, w| [n, w] }
memories = ports.filter_map { |n, *| n[/\Ao_(\w+)_addr\z/, 1] }
scalars = ports.filter_map { |n, dir, type, _| n if dir == "input" && type == "logic" && n != "i_start" } -
          memories.map { |m| "i_#{m}_rdata" }
result = width["o_result"]
wide = memories.find { |m| width["i_#{m}_rdata"] > 64 } and abort "veryl-board: a row of #{wide} has more than 64 bits"
bytes = ->(w) { (w + 7) / 8 }

# Bytes arrive into the top of `data`, so an element of B bytes ends up in its top 8B bits. Replies leave from the bottom.
data = 8 * [5 + (result ? bytes.call(result) : 0), 8].max
element = ->(w) { low = data - 8 * bytes.call(w); "data[#{low + w - 1}:#{low}]" }
sizes = ->(widths) { widths.each_with_index.map { |w, i| "            8'd#{i}: size = 4'd#{bytes.call(w)};" } }
wrap = ->(cond, a, b) { "if #{cond} ? #{a} : #{b}" }
extend_to = ->(expr, from, to) { from == to ? expr : "{#{to - from}'h0, #{expr}}" }

clk = pll ? "clk" : "i_clk" # one clock for everything
declarations = []
lines = []
memories.each do |m|
  a, w = width["o_#{m}_addr"], width["i_#{m}_rdata"]
  lanes = width["o_#{m}_we"] # a write enable for each element of the row
  index = memories.index(m)
  enable = lanes > 1 ? "logic<#{lanes}>" : "logic"
  here = "store && port == 8'd#{index}"
  here = "{(#{here}) repeat #{lanes}}" if lanes > 1
  declarations.push("var k_#{m}_addr: logic<#{a}>;", "var k_#{m}_we: #{enable};", "var k_#{m}_wdata: logic<#{w}>;", "var q_#{m}: logic<#{w}>;",
                    "var a_#{m}: logic<#{a}>;", "var w_#{m}: #{enable};", "var d_#{m}: logic<#{w}>;")
  lines << <<~VERYL
    assign a_#{m} = #{wrap.call("running", "k_#{m}_addr", "addr[#{a - 1}:0]")};
    assign w_#{m} = #{wrap.call("running", "k_#{m}_we", here)};
    assign d_#{m} = #{wrap.call("running", "k_#{m}_wdata", element.call(w))};
  VERYL
  # 16 bits a RAM: nextpnr 0.11.1 reports false hold violations on one of 32 bits (YosysHQ/nextpnr#1803).
  bits = [16, w / lanes].min
  (0...w).step(bits) do |low|
    high = [low + bits - 1, w - 1].min
    ram = "ram_#{m}_#{low}"
    declarations.push("#[sv(\"ram_style=\\\"block\\\"\")]", "var #{ram}: logic<#{high - low + 1}> [#{1 << a}];")
    lines << <<~VERYL
      always_ff (#{clk}) {
          if w_#{m}#{"[#{low * lanes / w}]" if lanes > 1} {
              #{ram}[a_#{m}] = d_#{m}[#{high}:#{low}];
          } else {
              q_#{m}[#{high}:#{low}] = #{ram}[a_#{m}];
          }
      }
    VERYL
  end
end
scalars.each_with_index do |s, i|
  declarations << "var k_#{s}: logic<#{width[s]}>;"
  lines << <<~VERYL
    always_ff (#{clk}) {
        if set && port == 8'd#{i} {
            k_#{s} = #{element.call(width[s])};
        }
    }
  VERYL
end
connections = ["i_clk: #{clk}", "i_rst: kernel_rst", "i_start: start", "o_done: done", "o_error: error"]
connections << "o_result: result" if result
memories.each do |m|
  connections.push("o_#{m}_addr: k_#{m}_addr", "i_#{m}_rdata: q_#{m}", "o_#{m}_we: k_#{m}_we", "o_#{m}_wdata: k_#{m}_wdata")
end
scalars.each { |s| connections << "#{s}: k_#{s}" }
reply = result ? "{#{extend_to.call("result", result, data - 40)}, cycles, status}" : extend_to.call("{cycles, status}", 40, data)

clocking = if pll
             <<~VERYL
               var clk: clock;
               inst pll: $sv::rPLL #(
                   FCLKIN   : "#{OSCILLATOR}",
                   IDIV_SEL : #{pll[:idiv]},
                   FBDIV_SEL: #{pll[:fbdiv]},
                   ODIV_SEL : #{pll[:odiv]},
                   DEVICE   : "GW2AR-18C",
               ) (
                   CLKIN   : i_clk ,
                   CLKFB   : 1'b0  ,
                   RESET   : 1'b0  ,
                   RESET_P : 1'b0  ,
                   FBDSEL  : 6'h0  ,
                   IDSEL   : 6'h0  ,
                   ODSEL   : 6'h0  ,
                   PSDA    : 4'h0  ,
                   DUTYDA  : 4'h0  ,
                   FDLY    : 4'h0  ,
                   CLKOUT  : clk   ,
                   LOCK    : locked,
                   CLKOUTP : _     ,
                   CLKOUTD : _     ,
                   CLKOUTD3: _     ,
               );
             VERYL
           else
             "assign locked = 1'b1;\n"
           end

top = <<~VERYL
  // Generated by scripts/veryl-board.rb for the kernel #{name}.
  module Top #(
      param DIV: u32 = #{divisor}, // clock cycles a bit
  ) (
      i_clk: input  #{pll ? 'logic' : 'clock'}   , // the oscillator
      i_rx : input  logic   ,
      o_tx : output logic   ,
      o_led: output logic<6>,
  ) {
      // 0 idle, 1 header, 2 data in, 3 address out, 4 data of the RAM, 5 reply, 6 run
      var state  : logic<3> ;
      var command: logic<8> ;
      var port   : logic<8> ;
      var count  : logic<16>;
      var addr   : logic<16>;
      var data   : logic<#{data}>;
      var left   : logic<4> ;
      var size   : logic<4> ;
      var idle   : logic<#{idle_bits}>;
      var store  : logic    ; // the element in `data` goes to the RAM
      var set    : logic    ; // or to a scalar
      var start  : logic    ;
      var stop   : logic    ;
      var running: logic    ;
      var cycles : logic<32>;
      var runs   : logic<4> ;
      var failed : logic    ;
      var done   : logic    ;
      var error  : logic    ;
      var status : logic<8> ;
      #{"var result : logic<#{result}>;" if result}
  #{declarations.join("\n").gsub(/^/, "    ")}

      var locked: logic;
  #{clocking.gsub(/^(?=.)/, "    ")}
      // Registers power up as 0, so this holds the reset for the first 15 cycles.
      var por  : logic<4>;
      var ready: logic   ;
      var alive: logic   ;
      always_ff (#{clk}) {
          if !locked {
              por = 0;
          } else if por != 4'd15 {
              por += 1;
          }
          ready = por == 4'd15;
          alive = ready && !stop;
      }
      var rst       : reset;
      var kernel_rst: reset;
      assign rst        = ready as reset;
      assign kernel_rst = alive as reset;

      // Receiver: `got` is high for one cycle with the byte in `rx_byte`.
      var rx_sync: logic<3> ;
      var rx_time: logic<16>;
      var rx_bit : logic<4> ;
      var rx_byte: logic<8> ;
      var got    : logic    ;
      always_ff (#{clk}, rst) {
          if_reset {
              rx_sync = 3'b111;
              rx_time = 0;
              rx_bit  = 0;
              rx_byte = 0;
              got     = 0;
          } else {
              rx_sync = {rx_sync[1:0], i_rx};
              got     = 0;
              if rx_bit == 0 {
                  if !rx_sync[2] {
                      rx_bit  = 1;
                      rx_time = (DIV / 2) as 16;
                  }
              } else if rx_time != 0 {
                  rx_time -= 1;
              } else {
                  rx_time = (DIV - 1) as 16;
                  rx_bit  += 1;
                  if rx_bit == 1 { // the middle of the start bit
                      if rx_sync[2] {
                          rx_bit = 0;
                      }
                  } else if rx_bit == 10 {
                      rx_bit = 0;
                      got    = rx_sync[2];
                  } else {
                      rx_byte = {rx_sync[2], rx_byte[7:1]};
                  }
              }
          }
      }

      // Transmitter: `send` for one cycle, when not `sending`, takes the low byte of `data`.
      var tx_bits: logic<10>;
      var tx_left: logic<4> ;
      var tx_time: logic<16>;
      var send   : logic    ;
      var sending: logic    ;
      assign sending = tx_left != 0;
      assign send    = state == 3'd5 && left != 0 && !sending;
      assign o_tx    = tx_bits[0];
      always_ff (#{clk}, rst) {
          if_reset {
              tx_bits = 10'h3ff;
              tx_left = 0;
              tx_time = 0;
          } else if send {
              tx_bits = {1'b1, data[7:0], 1'b0};
              tx_left = 10;
              tx_time = (DIV - 1) as 16;
          } else if sending {
              if tx_time != 0 {
                  tx_time -= 1;
              } else {
                  tx_time = (DIV - 1) as 16;
                  tx_bits = {1'b1, tx_bits[9:1]};
                  tx_left -= 1;
              }
          }
      }

      assign running = state == 3'd6;
      assign status  = if got ? 8'd3 : if error ? 8'd2 : 8'd1;
      assign o_led   = ~{runs, failed, ready};

      always_comb {
          size = 4'd1;
          if command == 8'h53 {
              case port {
  #{sizes.call(scalars.map { |s| width[s] }).map { |l| "    #{l}" }.join("\n")}
                  default: size = 4'd1;
              }
          } else {
              case port {
  #{sizes.call(memories.map { |m| width["i_#{m}_rdata"] }).map { |l| "    #{l}" }.join("\n")}
                  default: size = 4'd1;
              }
          }
      }

      always_ff (#{clk}, rst) {
          if_reset {
              state   = 0;
              command = 0;
              port    = 0;
              count   = 0;
              addr    = 0;
              data    = 0;
              left    = 0;
              idle    = 0;
              store   = 0;
              set     = 0;
              start   = 0;
              stop    = 0;
              cycles  = 0;
              runs    = 0;
              failed  = 0;
          } else {
              store = 0;
              set   = 0;
              start = 0;
              stop  = 0;
              idle  = if got || state == 0 ? 0 : idle + 1;
              if store {
                  addr += 1;
              }
              case state {
                  3'd0: if got {
                      command = rx_byte;
                      addr    = 0;
                      case rx_byte {
                          8'h50: { // P
                              data  = #{data}'h4b;
                              left  = 1;
                              count = 0;
                              state = 5;
                          }
                          8'h57, 8'h52: { // W, R
                              left  = 3;
                              state = 1;
                          }
                          8'h53: { // S
                              left  = 1;
                              state = 1;
                          }
                          8'h47: { // G
                              start  = 1;
                              cycles = 0;
                              state  = 6;
                          }
                          default: {}
                      }
                  }
                  3'd1: if got {
                      // PORT, then the two bytes of COUNT
                      if command == 8'h53 || left == 3 {
                          port = rx_byte;
                      } else {
                          count = {rx_byte, count[15:8]};
                      }
                      left -= 1;
                      if left == 1 {
                          left  = 0;
                          state = if command == 8'h52 ? 3 : 2;
                      }
                  } else if &idle {
                      state = 0;
                  }
                  3'd2: if command == 8'h57 && count == 0 {
                      state = 0;
                  } else if got {
                      data = {rx_byte, data[#{data - 1}:8]};
                      left += 1;
                      if left + 1 == size {
                          left  = 0;
                          count -= 1;
                          store = command == 8'h57;
                          set   = command == 8'h53;
                          if command == 8'h53 {
                              state = 0;
                          }
                      }
                  } else if &idle {
                      state = 0;
                  }
                  3'd3: state = if count == 0 ? 0 : 4;
                  3'd4: {
                      case port {
  #{memories.each_with_index.map { |m, i| "                        8'd#{i}: data = #{extend_to.call("q_#{m}", width["i_#{m}_rdata"], data)};" }.join("\n")}
                          default: data = 0;
                      }
                      left  = size;
                      count -= 1;
                      addr  += 1;
                      state = 5;
                  }
                  3'd5: if send {
                      data = {8'h0, data[#{data - 1}:8]};
                      left -= 1;
                  } else if left == 0 && !sending {
                      state = if command == 8'h52 ? 3 : 0;
                  }
                  3'd6: if !start {
                      cycles += 1;
                      if got || done || error {
                          data   = #{reply};
                          left   = #{5 + (result ? bytes.call(result) : 0)};
                          stop   = got;
                          runs   += 1;
                          failed = got || error;
                          state  = 5;
                      }
                  }
                  default: state = 0;
              }
          }
      }

  #{lines.join("\n").gsub(/^(?=.)/, "    ")}
      inst kernel: #{name} (
  #{connections.map { |c| "        #{c}," }.join("\n")}
      );
  }
VERYL

FileUtils.mkdir_p("#{outdir}/src")
FileUtils.cp(kernel, "#{outdir}/src/#{name}.veryl")
File.write("#{outdir}/src/top.veryl", top)
# A synchronous reset: with the default, asynchronous one, the reset is a flip-flop's CLEAR, and nextpnr times paths that
# go in there and out of Q, which only matter while it is held. That held the kernels 6% to 33% below what they reach.
File.write("#{outdir}/Veryl.toml", <<~TOML)
  [project]
  name = "board"
  version = "0.1.0"
  [build]
  reset_type = "sync_low"
  sources = ["src"]
  target = {type = "directory", path = "target"}
TOML
pins = { "i_clk" => 4, "o_tx" => 69, "i_rx" => 70, **(0..5).to_h { |i| ["o_led[#{i}]", 15 + i] } }
File.write("#{outdir}/tn20k.cst", pins.map { |pin, at| "IO_LOC \"#{pin}\" #{at};\nIO_PORT \"#{pin}\" IO_TYPE=LVCMOS33;\n" }.join)
