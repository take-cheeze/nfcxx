"""A kernel of scripts/pathb-veryl-emit.rb as a LiteX peripheral (docs/notes/veryl-fpga.md, "LiteX").

    from veryl_litex import add_kernel
    add_kernel(soc, "matmul.veryl")

Every memory port of the kernel becomes a RAM on the SoC's bus, laid out as the C array it stands for: the firmware writes
int16_t a[64] at MATMUL_A_BASE. The rest is in CSRs (NAME_ is the kernel's name):
    NAME_start     write 1: run the kernel; its RAMs must be left alone until it stops
    NAME_status    0 before the first run and while it runs, 1 when it has finished, 2 when it stopped with o_error
    NAME_cycles    how long the last run took
    NAME_result    what the kernel returned, if it returns something
    NAME_arg_N     the scalar argument N
"""
import os
import re
import subprocess

from migen import Cat, If, Instance, ClockSignal, ResetSignal, Memory, NO_CHANGE, Signal, Mux, Array, log2_int, Replicate
from litex.gen import LiteXModule
from litex.soc.interconnect import wishbone
from litex.soc.interconnect.csr import CSRStatus, CSRStorage
from litex.soc.integration.soc import SoCRegion

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class KernelRAM(LiteXModule):
    """The RAM of one memory port. The kernel has it while `running` is high, the bus otherwise. The port reads `width` bits
    at one of `depth` addresses and has a write enable for each of the `lanes` elements in them."""

    def __init__(self, depth, width, running, lanes=1):
        if width not in (8, 16, 32, 64):
            raise ValueError(f"veryl_litex: a memory port of {width} bits")
        row = max(width, 32)
        rows = max(depth * width // row, 1)
        self.size = rows * row // 8
        self.bus = bus = wishbone.Interface(data_width=32, address_width=32, addressing="word")
        self.addr, self.rdata = Signal(max=max(depth, 2)), Signal(width)
        self.we, self.wdata = Signal(lanes), Signal(width)

        # # #

        per_row, words = row // width, row // 32
        address = Signal(max=max(rows, 2))
        column = Signal(max=max(per_row, 2))  # the kernel's element in the row
        word = Signal(max=max(words, 2))      # the bus's word in the row
        column_read, word_read = Signal.like(column), Signal.like(word)
        data, enable = Signal(row), Signal(row // 8)
        row_read = Signal(row)
        access = Signal()
        col_bits, word_bits = log2_int(per_row), log2_int(words)
        self.comb += [
            access.eq(bus.cyc & bus.stb & ~bus.ack & ~running),
            column.eq(self.addr[:col_bits] if col_bits else 0),
            word.eq(bus.adr[:word_bits] if word_bits else 0),
            If(running,
                address.eq(self.addr[col_bits:]),
                data.eq(Replicate(self.wdata, per_row)),
                enable.eq(Cat(*[Replicate(self.we[i], width // lanes // 8) for i in range(lanes)]) << (column * (width // 8))),
            ).Else(
                address.eq(bus.adr[word_bits:]),
                data.eq(Replicate(bus.dat_w, words)),
                enable.eq(Mux(access & bus.we, bus.sel, 0) << (word * 4)),
            ),
            self.rdata.eq(Array(row_read[i * width:(i + 1) * width] for i in range(per_row))[column_read]),
            bus.dat_r.eq(Array(row_read[i * 32:(i + 1) * 32] for i in range(words))[word_read]),
        ]
        self.sync += [bus.ack.eq(access), column_read.eq(column), word_read.eq(word)]
        # 16 bits a RAM: nextpnr 0.11.1 reports false hold violations on one of 32 bits (YosysHQ/nextpnr#1803).
        for low in range(0, row, 16):
            memory = Memory(16, rows)
            port = memory.get_port(write_capable=True, we_granularity=8, mode=NO_CHANGE)
            self.specials += memory, port
            self.comb += [
                port.adr.eq(address),
                port.dat_w.eq(data[low:low + 16]),
                port.we.eq(enable[low // 8:low // 8 + 2]),
                row_read[low:low + 16].eq(port.dat_r),
            ]


class VerylKernel(LiteXModule):
    """The kernel in the file `veryl`, compiled to SystemVerilog in `build_dir`."""

    def __init__(self, platform, veryl, build_dir):
        with open(veryl) as f:
            text = f.read()
        module = re.search(r"^module (\w+) \(\n(.*?)^\) \{", text, re.M | re.S)
        if not module:
            raise ValueError(f"veryl_litex: no module in {veryl}")
        self.kernel = name = module[1]
        ports = {n: (way, kind, int(bits or 1)) for n, way, kind, bits in
                 re.findall(r"^\s*(\w+)\s*:\s*(input|output)\s+(\w+)(?:<(\d+)>)?,", module[2], re.M)}
        memories = [m[1] for m in (re.fullmatch(r"o_(\w+)_addr", n) for n in ports) if m]
        scalars = [n for n, (way, kind, _) in ports.items() if way == "input" and kind == "logic" and n != "i_start"
                   and n not in {f"i_{m}_rdata" for m in memories}]

        self.start = CSRStorage(description="Write 1 to run the kernel.")
        self.status = CSRStatus(2, description="0: not finished, 1: finished, 2: stopped with an error.")
        self.cycles = CSRStatus(32, description="Clock cycles of the last run.")

        # # #

        self.running = running = Signal()
        first, done, error, reset_n = Signal(), Signal(), Signal(), Signal()
        self.sync += [
            reset_n.eq(1),
            first.eq(0),
            If(running,
                If(~first,
                    self.cycles.status.eq(self.cycles.status + 1),
                    If(done | error,
                        running.eq(0),
                        self.status.status.eq(Mux(error, 2, 1)),
                    ),
                ),
            ).Elif(self.start.re & self.start.storage,
                running.eq(1),
                first.eq(1),
                self.status.status.eq(0),
                self.cycles.status.eq(0),
            ),
        ]
        wires = dict(i_i_clk=ClockSignal("sys"), i_i_rst=reset_n & ~ResetSignal("sys"), i_i_start=first, o_o_done=done, o_o_error=error)
        if "o_result" in ports:
            result = Signal(ports["o_result"][2])
            self.result = CSRStatus(len(result), description="What the kernel returned.")
            self.sync += If(running & ~first & done, self.result.status.eq(result))
            wires["o_o_result"] = result
        for scalar in scalars:
            csr = CSRStorage(ports[scalar][2], name=f"arg_{scalar.removeprefix('i_')}", description="An argument.")
            setattr(self, csr.name, csr)
            wires[f"i_{scalar}"] = csr.storage
        self.rams = {}
        for m in memories:
            ram = KernelRAM(1 << ports[f"o_{m}_addr"][2], ports[f"i_{m}_rdata"][2], running, ports[f"o_{m}_we"][2])
            setattr(self, f"ram_{m}", ram)
            self.rams[m] = ram
            wires.update({f"o_o_{m}_addr": ram.addr, f"i_i_{m}_rdata": ram.rdata, f"o_o_{m}_we": ram.we, f"o_o_{m}_wdata": ram.wdata})
        # The CPU's bus never waits for the kernel: an access while it runs would, so the RAMs answer it with an error.
        for ram in self.rams.values():
            self.comb += ram.bus.err.eq(ram.bus.cyc & ram.bus.stb & running)
        self.specials += Instance(f"nfcxx_{name}", **wires)

        project = os.path.join(os.path.abspath(build_dir), name)
        os.makedirs(os.path.join(project, "src"), exist_ok=True)
        with open(os.path.join(project, "src", f"{name}.veryl"), "w") as f:
            f.write(text)
        with open(os.path.join(project, "Veryl.toml"), "w") as f:
            f.write('[project]\nname = "nfcxx"\nversion = "0.1.0"\n[build]\nsources = ["src"]\n'
                    'target = {type = "directory", path = "target"}\n')
        subprocess.run([os.environ.get("VERYL", f"{ROOT}/build/veryl/bin/veryl"), "build", "--quiet"], cwd=project, check=True)
        platform.add_source(os.path.join(project, "target", f"{name}.sv"))


def add_kernel(soc, veryl, build_dir="build/kernels"):
    """Put the kernel in the SoC: its CSRs under its name, each memory port as a bus region NAME_PORT."""
    kernel = VerylKernel(soc.platform, veryl, build_dir)
    soc.add_module(name=kernel.kernel, module=kernel)
    for m, ram in kernel.rams.items():
        soc.bus.add_slave(name=f"{kernel.kernel}_{m}", slave=ram.bus, region=SoCRegion(size=ram.size, cached=False))
    return kernel
