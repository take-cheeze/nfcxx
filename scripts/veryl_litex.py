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
add_kernel(..., dma="sdram") has the same registers, and copies over a port of its own to LiteDRAM instead of the bus: a word
a cycle, but the arrays have to be in main_ram (else status 3), whose data has to be 32 bits a cycle, and the SoC must have
no L2 cache (add_sdram(l2_cache_size=0)), as the copies would go behind its back.
With add_kernel(..., strided=("P",)) the copies of P can be of several blocks, which are one after the other in the RAM:
    NAME_dma_P_more    how many blocks there are after the first; 0 for one block
    NAME_dma_P_stride  the bytes from the start of a block to the next one's in the SoC's memory, a multiple of 4
The bytes to load or store are then those of one block, a multiple of 4 if there are more.
A CPU with a data cache does not see what a store changed until it flushes that cache (`flush_cpu_dcache()`).
"""
import os
import re
import subprocess

from migen.genlib.fsm import FSM, NextState, NextValue
from migen import Cat, If, Instance, ClockSignal, ResetSignal, Memory, NO_CHANGE, Signal, Mux, Array, log2_int, Replicate
from litex.build.yosys_wrapper import YosysWrapper
from litex.gen import LiteXModule
from litex.soc.interconnect import stream, wishbone
from litex.soc.interconnect.csr import CSR, CSRStatus, CSRStorage
from litex.soc.interconnect.csr_eventmanager import EventManager, EventSourcePulse
from litex.soc.integration.soc import SoCRegion

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class KernelRAM(LiteXModule):
    """The RAM of one memory port. The kernel has it while `running` is high, the copier (`dma_adr`, a word of 32 bits,
    `dma_we` and `dma_dat_w`; what it reads is `bus.dat_r`) while `dma` is, and the bus otherwise. The port reads `width`
    bits at one of `depth` addresses, the first `used` of which exist, and has a write enable for each of the `lanes` elements
    in them."""

    def __init__(self, depth, width, running, lanes=1, used=None):
        if width not in (8, 16, 32, 64, 128, 256):
            raise ValueError(f"veryl_litex: a memory port of {width} bits")
        row = max(width, 32)
        rows = max(((used or depth) * width + row - 1) // row, 1)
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
        # 16 bits a RAM: nextpnr 0.11.1 reports false hold violations on one of 32 bits (YosysHQ/nextpnr#1803). A block RAM
        # has 1024 of them. A few rows more would take as many again, so they are a RAM of their own, which becomes LUTs.
        blocks = rows // 1024 * 1024
        parts = [blocks, rows - blocks] if blocks and 0 < rows - blocks <= 128 else [rows]
        tail, tail_read = Signal(), Signal()
        if len(parts) > 1:
            self.comb += tail.eq(address >= blocks)
            self.sync += tail_read.eq(tail)
        for low in range(0, row, 16):
            read = []
            for part, size in enumerate(parts):
                memory = Memory(16, size)
                port = memory.get_port(write_capable=True, we_granularity=8, mode=NO_CHANGE)
                self.specials += memory, port
                self.comb += [
                    port.adr.eq(address),
                    port.dat_w.eq(data[low:low + 16]),
                    port.we.eq(Mux(tail == part, enable[low // 8:low // 8 + 2], 0)),
                ]
                read.append(port.dat_r)
            self.comb += row_read[low:low + 16].eq(Mux(tail_read, read[-1], read[0]))


class VerylKernel(LiteXModule):
    """The kernel in the file `veryl`, compiled to SystemVerilog in `build_dir`. With `dma`, `dma_bus` is the bus master
    of its copies; with `port`, a 32-bit LiteDRAMNativePort whose memory is `region` of the bus, they go there instead."""

    def __init__(self, platform, veryl, build_dir, dma=False, port=None, region=None, strided=()):
        with open(veryl) as f:
            text = f.read()
        module = re.search(r"^module (\w+) \(\n(.*?)^\) \{", text, re.M | re.S)
        if not module:
            raise ValueError(f"veryl_litex: no module in {veryl}")
        self.kernel = name = module[1]
        ports = {n: (way, kind, int(bits or 1)) for n, way, kind, bits in
                 re.findall(r"^\s*(\w+)\s*:\s*(input|output)\s+(\w+)(?:<(\d+)>)?,", module[2], re.M)}
        elements = re.search(r"^// Elements: (.*)\.$", text, re.M)
        elements = {n: int(count) for n, count in re.findall(r"(\w+) (\d+)", elements[1])} if elements else {}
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
        bases, loads, stores, mores, strides = [], [], [], [], []
        for m in memories:
            depth, lanes = 1 << ports[f"o_{m}_addr"][2], ports[f"o_{m}_we"][2]
            ram = KernelRAM(depth, ports[f"i_{m}_rdata"][2], running, lanes, elements.get(m, depth * lanes) // lanes)
            setattr(self, f"ram_{m}", ram)
            self.rams[m] = ram
            wires.update({f"o_o_{m}_addr": ram.addr, f"i_i_{m}_rdata": ram.rdata, f"o_o_{m}_we": ram.we, f"o_o_{m}_wdata": ram.wdata})
            for what, values, bits in (("base", bases, 30), ("load", loads, ram.size.bit_length()), ("store", stores, ram.size.bit_length()),
                                       ("more", mores, 12), ("stride", strides, 30)):
                if not dma:
                    break
                if what in ("more", "stride") and m not in strided:
                    values.append(0)
                    continue
                # Not CSRStorage: reading them back would cost as much as the copier.
                csr = CSR(32, name=f"dma_{m}_{what}")
                setattr(self, csr.name, csr)
                value = Signal(bits)
                self.sync += If(csr.re, value.eq(csr.r[2:] if what in ("base", "stride") else csr.r))
                values.append(value)

        if set(strided) - set(memories if dma else ()):
            raise ValueError(f"veryl_litex: strided copies of {strided}, but {name} copies {memories if dma else 'nothing'}")

        # Copy in, run, copy out. `turn` is the memory port a copy is at, `word` the word of 32 bits in it, `address` that
        # word's in the SoC's memory and `left` the bytes still to go.
        count = len(memories) if dma else 0
        size = max(ram.size for ram in self.rams.values()) if memories else 4
        turn, word, left = Signal(max=max(count + 1, 2)), Signal(max=size // 4 + 1), Signal(max=size + 1)
        base, load, store, address = Signal(30), Signal.like(left), Signal.like(left), Signal(30)
        # `block` is where the block began that the copy is in, `blocks` how many there are after it.
        more, stride, block, next_block, blocks = Signal(12), Signal(30), Signal(30), Signal(30), Signal(12)
        self.comb += [now.eq(Array(csrs + [0])[turn]) for now, csrs in ((base, bases), (load, loads), (store, stores), (more, mores), (stride, strides))]
        self.comb += next_block.eq(block + stride)
        last = Signal()
        self.fsm = fsm = FSM(reset_state="IDLE")
        copying, storing = Signal(), Signal()
        loaded, stored, loaded_word = Signal(), Signal(), Signal(32) # a word came for the RAM, or the RAM's word went
        store_word, store_bytes = Signal(32), Signal(4)
        self.comb += [
            last.eq(left <= 4),
            store_word.eq(Array([ram.bus.dat_r for ram in self.rams.values()] + [0])[turn]),
            store_bytes.eq(Mux(left < 4, Array([0, 1, 3, 7])[left[:2]], 15)),
            self.ev.done.trigger.eq(fsm.ongoing("FINISH")),
            running.eq(fsm.ongoing("START") | fsm.ongoing("RUN")),
            start.eq(fsm.ongoing("START")),
        ]
        for i, ram in enumerate(self.rams.values()):
            self.comb += [
                ram.dma.eq(~fsm.ongoing("IDLE") & ~running),
                # What a store sends next has to be read while this word goes.
                ram.dma_adr.eq(Mux(stored, word + 1, word)),
                ram.dma_dat_w.eq(loaded_word),
                ram.dma_we.eq(loaded & (turn == i)),
                # The CPU's bus never waits for the kernel: an access while it has the RAM would, so that is an error.
                ram.bus.err.eq(ram.bus.cyc & ram.bus.stb & (running | ram.dma)),
            ]
        fsm.act("IDLE",
            If(self.start.re & self.start.storage,
                NextValue(self.status.status, 0),
                NextValue(self.cycles.status, 0),
                NextValue(turn, 0),
                NextState("LOAD-NEXT"),
            ),
        )
        fsm.act("LOAD-NEXT",
            If(turn == count,
                NextState("START"),
            ).Elif(load == 0,
                NextValue(turn, turn + 1),
            ).Else(
                NextValue(word, 0),
                NextValue(address, base),
                NextValue(block, base),
                NextValue(blocks, more),
                NextValue(left, load),
                NextState("LOAD"),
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
                NextValue(turn, 0),
                NextState("STORE-NEXT"),
            ),
        )
        fsm.act("STORE-NEXT",
            If(turn == count,
                NextValue(self.status.status, 1),
                NextState("FINISH"),
            ).Elif(store == 0,
                NextValue(turn, turn + 1),
            ).Else(
                NextValue(word, 0),
                NextValue(address, base),
                NextValue(block, base),
                NextValue(blocks, more),
                NextValue(left, store),
                NextState("STORE-READ"),
            ),
        )
        fsm.act("STORE-READ", NextState("STORE"))

        def advance():  # to the next word; `left` gets 0 after the last block's
            return [
                NextValue(address, address + 1),
                NextValue(left, left - 4),
                If(last,
                    NextValue(left, 0),
                    If(blocks != 0,
                        NextValue(address, next_block), NextValue(block, next_block), NextValue(blocks, blocks - 1),
                        NextValue(left, Mux(storing, store, load)),
                    ),
                ),
            ]
        bus_error = [NextValue(self.status.status, 3), NextState("FINISH")]
        if port is None:
            self.comb += [
                bus.adr.eq(address), bus.dat_w.eq(store_word), bus.sel.eq(Mux(storing, store_bytes, 15)), bus.we.eq(storing),
                bus.cyc.eq(copying), bus.stb.eq(copying), loaded_word.eq(bus.dat_r),
                loaded.eq(copying & ~storing & bus.ack), stored.eq(storing & bus.ack),
            ]

            def step(following):
                return If(bus.ack,
                    NextValue(word, word + 1), *advance(),
                    If(last & (blocks == 0), NextValue(turn, turn + 1), NextState(following)),
                ).Elif(bus.err, *bus_error)
        else:
            # A request a cycle. What it reads comes later, in order, and cannot be held up: the RAM always takes it. What
            # it writes is taken later: it waits in `data`, deeper than a bank's queue of requests so that this seldom fills.
            self.data = data = stream.SyncFIFO([("data", 32), ("we", 4)], 16)
            inside, asked, waiting = Signal(), Signal(), Signal(max=size // 4 + 1) # words asked for that did not come yet
            size_bits = log2_int(region.size // 4)
            self.comb += [
                inside.eq(address[size_bits:] == region.origin // 4 >> size_bits),
                port.cmd.valid.eq(copying & inside & (left != 0) & (~storing | data.sink.ready)),
                port.cmd.we.eq(storing), port.cmd.addr.eq(address), port.cmd.last.eq(last),
                asked.eq(port.cmd.valid & port.cmd.ready),
                stored.eq(storing & asked), loaded.eq(port.rdata.valid), loaded_word.eq(port.rdata.data),
                port.rdata.ready.eq(1),
                data.sink.valid.eq(stored), data.sink.data.eq(store_word), data.sink.we.eq(store_bytes),
                port.wdata.valid.eq(data.source.valid), port.wdata.data.eq(data.source.data), port.wdata.we.eq(data.source.we),
                data.source.ready.eq(port.wdata.ready),
            ]
            self.sync += waiting.eq(waiting + (asked & ~storing) - loaded)

            def step(following):
                return [
                    If(asked, *advance()),
                    If(stored | loaded, NextValue(word, word + 1)),
                    If((waiting == 0) & ~data.source.valid,
                        If(left == 0, NextValue(turn, turn + 1), NextState(following)).Elif(~inside, *bus_error),
                    ),
                ]
        fsm.act("LOAD", copying.eq(1), step("LOAD-NEXT"))
        fsm.act("STORE", copying.eq(1), storing.eq(1), step("STORE-NEXT"))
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


def add_kernel(soc, veryl, build_dir="build/kernels", dma=False, strided=()):
    """Put the kernel in the SoC: its CSRs under its name, each memory port as a bus region NAME_PORT, if the SoC has
    interrupts its event as the interrupt NAME, and with `dma` its copier as the bus master NAME_dma or, if that is "sdram", as
    a port of soc.sdram. `strided` are the memory ports whose copies can be of several blocks."""
    port = region = None
    if dma == "sdram":
        region = soc.bus.regions["main_ram"]
        if hasattr(soc, "l2_cache"):
            raise ValueError('veryl_litex: dma="sdram" in a SoC with an L2 cache; use add_sdram(l2_cache_size=0)')
        if soc.sdram.crossbar.controller.data_width != 32 or region.origin % region.size:
            raise ValueError('veryl_litex: dma="sdram" needs an SDRAM of 32 bits a cycle, at a multiple of its size')
        port = soc.sdram.crossbar.get_port()
    kernel = VerylKernel(soc.platform, veryl, build_dir, dma, port, region, strided)
    soc.add_module(name=kernel.kernel, module=kernel)
    if dma and port is None:
        soc.bus.add_master(name=f"{kernel.kernel}_dma", master=kernel.dma_bus)
    if soc.irq.enabled:
        soc.irq.add(kernel.kernel, use_loc_if_exists=True)
    for m, ram in kernel.rams.items():
        soc.bus.add_slave(name=f"{kernel.kernel}_{m}", slave=ram.bus, region=SoCRegion(size=ram.size, cached=False))
    return kernel


def registers_in_pads(platform, fabric=()):
    """For a SoC on a GW2A with the open tools: put the flip-flop at each pin into its pad, but for the pins in `fabric`. The
    SDRAM's signals then take the same time in every layout; else their flip-flops are anywhere on the chip, and nothing tells
    nextpnr when they have to arrive. gowin_pack has to be later than Apycula 0.36: that and older ones leave the flip-flops in
    the pads switched off, without a word. Those with a set input or an enable did not work with the later one either."""
    toolchain = platform.toolchain
    toolchain._pnr_opts += "--vopt ireg_in_iob --vopt oreg_in_iob --vopt ioreg_in_iob "
    template = toolchain._yosys_template or YosysWrapper._default_template
    keep_out = [f"setattr -set NOIOBFF 1 w:{pin} %ci1:+OBUF[O] w:{pin} %co1:+IBUF[I] %u t:*BUF %i" for pin in fabric]
    toolchain._yosys_template = template[:-1] + keep_out + template[-1:] # before it writes the netlist
