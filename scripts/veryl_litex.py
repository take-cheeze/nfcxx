"""A kernel of scripts/pathb-veryl-emit.rb as a LiteX peripheral (docs/notes/veryl-fpga.md, "LiteX").

    from veryl_litex import add_kernel
    add_kernel(soc, "matmul.veryl")

Every memory port of the kernel becomes a RAM on the SoC's bus, laid out as the C array it stands for: the firmware writes
int16_t a[64] at MATMUL_A_BASE. The rest is in CSRs (NAME_ is the kernel's name):
    NAME_start     write 1: run the kernel; its RAMs must be left alone until it stops
    NAME_status    0 before the first run and while it runs, 1 when it has finished, 2 when it stopped with o_error, 3 when
                   a copy (below) got a bus error
    NAME_cycles    how long the kernel ran the last time
    NAME_result    what the kernel returned, if it returns something
    NAME_arg_N     the scalar argument N
    NAME_ev_*      LiteX's event registers: the event `done` is raised when status leaves 0, and is the interrupt NAME

With add_kernel(..., dma=True) the kernel also copies by itself, as a master of the SoC's bus, so that the CPU need not. For
a memory port P, in registers that can only be written and are 0 after a reset:
    NAME_dma_P_base    where the array is in the SoC's memory, a multiple of 4
    NAME_dma_P_load    the bytes to copy from there into the RAM before the kernel runs; 0 for none
    NAME_dma_P_store   the bytes to copy from the RAM to there once it has finished without an error; 0 for none
A CPU with a data cache does not see what a store changed until it flushes that cache (`flush_cpu_dcache()`).
"""
import os
import re
import subprocess

from migen.genlib.fsm import FSM, NextState, NextValue
from migen import Cat, If, Instance, ClockSignal, ResetSignal, Memory, NO_CHANGE, Signal, Mux, Array, log2_int, Replicate
from litex.gen import LiteXModule
from litex.soc.interconnect import wishbone
from litex.soc.interconnect.csr import CSR, CSRStatus, CSRStorage
from litex.soc.interconnect.csr_eventmanager import EventManager, EventSourcePulse
from litex.soc.integration.soc import SoCRegion

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class KernelRAM(LiteXModule):
    """The RAM of one memory port. The kernel has it while `running` is high, the copier (`dma_adr`, a word of 32 bits,
    `dma_we` and `dma_dat_w`; what it reads is `bus.dat_r`) while `dma` is, and the bus otherwise. The port reads `width`
    bits at one of `depth` addresses and has a write enable for each of the `lanes` elements in them."""

    def __init__(self, depth, width, running, lanes=1):
        if width not in (8, 16, 32, 64):
            raise ValueError(f"veryl_litex: a memory port of {width} bits")
        row = max(width, 32)
        rows = max(depth * width // row, 1)
        self.size = rows * row // 8
        self.bus = bus = wishbone.Interface(data_width=32, address_width=32, addressing="word")
        self.addr, self.rdata = Signal(max=max(depth, 2)), Signal(width)
        self.we, self.wdata = Signal(lanes), Signal(width)
        self.dma, self.dma_adr, self.dma_we, self.dma_dat_w = Signal(), Signal(30), Signal(), Signal(32)

        # # #

        per_row, words = row // width, row // 32
        address = Signal(max=max(rows, 2))
        column = Signal(max=max(per_row, 2))  # the kernel's element in the row
        word = Signal(max=max(words, 2))      # the bus's word in the row
        column_read, word_read = Signal.like(column), Signal.like(word)
        data, enable = Signal(row), Signal(row // 8)
        row_read = Signal(row)
        access = Signal()
        word_address = Signal(30)
        col_bits, word_bits = log2_int(per_row), log2_int(words)
        self.comb += [
            access.eq(bus.cyc & bus.stb & ~bus.ack & ~running & ~self.dma),
            word_address.eq(Mux(self.dma, self.dma_adr, bus.adr)),
            column.eq(self.addr[:col_bits] if col_bits else 0),
            word.eq(word_address[:word_bits] if word_bits else 0),
            If(running,
                address.eq(self.addr[col_bits:]),
                data.eq(Replicate(self.wdata, per_row)),
                enable.eq(Cat(*[Replicate(self.we[i], width // lanes // 8) for i in range(lanes)]) << (column * (width // 8))),
            ).Else(
                address.eq(word_address[word_bits:]),
                data.eq(Replicate(Mux(self.dma, self.dma_dat_w, bus.dat_w), words)),
                enable.eq(Mux(self.dma, Replicate(self.dma_we, 4), Mux(access & bus.we, bus.sel, 0)) << (word * 4)),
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
    """The kernel in the file `veryl`, compiled to SystemVerilog in `build_dir`. With `dma`, `dma_bus` is the bus master
    of its copies."""

    def __init__(self, platform, veryl, build_dir, dma=False):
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
        self.status = CSRStatus(2, description="0: not finished, 1: finished, 2: stopped with an error, 3: bus error in a copy.")
        self.cycles = CSRStatus(32, description="Clock cycles the kernel ran the last time.")
        self.ev = EventManager()
        self.ev.done = EventSourcePulse(description="The status left 0.")
        self.ev.finalize()
        self.dma_bus = bus = wishbone.Interface(data_width=32, address_width=32, addressing="word")

        # # #

        self.running = running = Signal()
        done, error, reset_n, start = Signal(), Signal(), Signal(), Signal()
        self.sync += reset_n.eq(1)
        wires = dict(i_i_clk=ClockSignal("sys"), i_i_rst=reset_n & ~ResetSignal("sys"), i_i_start=start, o_o_done=done, o_o_error=error)
        result = None
        if "o_result" in ports:
            result = Signal(ports["o_result"][2])
            self.result = CSRStatus(len(result), description="What the kernel returned.")
            wires["o_o_result"] = result
        for scalar in scalars:
            csr = CSRStorage(ports[scalar][2], name=f"arg_{scalar.removeprefix('i_')}", description="An argument.")
            setattr(self, csr.name, csr)
            wires[f"i_{scalar}"] = csr.storage
        self.rams = {}
        bases, loads, stores = [], [], []
        for m in memories:
            ram = KernelRAM(1 << ports[f"o_{m}_addr"][2], ports[f"i_{m}_rdata"][2], running, ports[f"o_{m}_we"][2])
            setattr(self, f"ram_{m}", ram)
            self.rams[m] = ram
            wires.update({f"o_o_{m}_addr": ram.addr, f"i_i_{m}_rdata": ram.rdata, f"o_o_{m}_we": ram.we, f"o_o_{m}_wdata": ram.wdata})
            for what, values, bits in (("base", bases, 30), ("load", loads, ram.size.bit_length()), ("store", stores, ram.size.bit_length())):
                if not dma:
                    break
                # Not CSRStorage: reading them back would cost as much as the copier.
                csr = CSR(32, name=f"dma_{m}_{what}")
                setattr(self, csr.name, csr)
                value = Signal(bits)
                self.sync += If(csr.re, value.eq(csr.r[2:] if what == "base" else csr.r))
                values.append(value)

        # Copy in, run, copy out. `port` is the memory port a copy is at, `word` the word of 32 bits in it, `address` that
        # word's in the SoC's memory and `left` the bytes still to go.
        count = len(memories) if dma else 0
        size = max(ram.size for ram in self.rams.values()) if memories else 4
        port, word, left = Signal(max=max(count + 1, 2)), Signal(max=size // 4 + 1), Signal(max=size + 1)
        base, load, store, address = Signal(30), Signal.like(left), Signal.like(left), Signal(30)
        self.comb += [now.eq(Array(csrs + [0])[port]) for now, csrs in ((base, bases), (load, loads), (store, stores))]
        last = Signal()
        self.fsm = fsm = FSM(reset_state="IDLE")
        copying, storing = Signal(), Signal()
        advance = [NextValue(word, word + 1), NextValue(address, address + 1), NextValue(left, left - 4)]
        self.comb += [
            last.eq(left <= 4),
            bus.adr.eq(address),
            bus.dat_w.eq(Array([ram.bus.dat_r for ram in self.rams.values()] + [0])[port]),
            bus.sel.eq(Mux(storing & (left < 4), Array([0, 1, 3, 7])[left[:2]], 15)),
            bus.we.eq(storing),
            bus.cyc.eq(copying),
            bus.stb.eq(copying),
            self.ev.done.trigger.eq(fsm.ongoing("FINISH")),
            running.eq(fsm.ongoing("START") | fsm.ongoing("RUN")),
            start.eq(fsm.ongoing("START")),
        ]
        for i, ram in enumerate(self.rams.values()):
            self.comb += [
                ram.dma.eq(~fsm.ongoing("IDLE") & ~running),
                # What a store sends next has to be read while the bus acknowledges this word.
                ram.dma_adr.eq(Mux(storing & bus.ack, word + 1, word)),
                ram.dma_dat_w.eq(bus.dat_r),
                ram.dma_we.eq(copying & ~storing & bus.ack & (port == i)),
                # The CPU's bus never waits for the kernel: an access while it has the RAM would, so that is an error.
                ram.bus.err.eq(ram.bus.cyc & ram.bus.stb & (running | ram.dma)),
            ]
        fsm.act("IDLE",
            If(self.start.re & self.start.storage,
                NextValue(self.status.status, 0),
                NextValue(self.cycles.status, 0),
                NextValue(port, 0),
                NextState("LOAD-NEXT"),
            ),
        )
        fsm.act("LOAD-NEXT",
            If(port == count,
                NextState("START"),
            ).Elif(load == 0,
                NextValue(port, port + 1),
            ).Else(
                NextValue(word, 0),
                NextValue(address, base),
                NextValue(left, load),
                NextState("LOAD"),
            ),
        )
        fsm.act("LOAD",
            copying.eq(1),
            If(bus.ack,
                *advance,
                If(last, NextValue(port, port + 1), NextState("LOAD-NEXT")),
            ).Elif(bus.err,
                NextValue(self.status.status, 3),
                NextState("FINISH"),
            ),
        )
        fsm.act("START", NextState("RUN"))
        fsm.act("RUN",
            NextValue(self.cycles.status, self.cycles.status + 1),
            If(error,
                NextValue(self.status.status, 2),
                NextState("FINISH"),
            ).Elif(done,
                *([NextValue(self.result.status, result)] if result is not None else []),
                NextValue(port, 0),
                NextState("STORE-NEXT"),
            ),
        )
        fsm.act("STORE-NEXT",
            If(port == count,
                NextValue(self.status.status, 1),
                NextState("FINISH"),
            ).Elif(store == 0,
                NextValue(port, port + 1),
            ).Else(
                NextValue(word, 0),
                NextValue(address, base),
                NextValue(left, store),
                NextState("STORE-READ"),
            ),
        )
        fsm.act("STORE-READ", NextState("STORE"))
        fsm.act("STORE",
            copying.eq(1),
            storing.eq(1),
            If(bus.ack,
                *advance,
                If(last, NextValue(port, port + 1), NextState("STORE-NEXT")),
            ).Elif(bus.err,
                NextValue(self.status.status, 3),
                NextState("FINISH"),
            ),
        )
        fsm.act("FINISH", NextState("IDLE"))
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


def add_kernel(soc, veryl, build_dir="build/kernels", dma=False):
    """Put the kernel in the SoC: its CSRs under its name, each memory port as a bus region NAME_PORT, if the SoC has
    interrupts its event as the interrupt NAME, and with `dma` its copier as the bus master NAME_dma."""
    kernel = VerylKernel(soc.platform, veryl, build_dir, dma)
    soc.add_module(name=kernel.kernel, module=kernel)
    if dma:
        soc.bus.add_master(name=f"{kernel.kernel}_dma", master=kernel.dma_bus)
    if soc.irq.enabled:
        soc.irq.add(kernel.kernel, use_loc_if_exists=True)
    for m, ram in kernel.rams.items():
        soc.bus.add_slave(name=f"{kernel.kernel}_{m}", slave=ram.bus, region=SoCRegion(size=ram.size, cached=False))
    return kernel
