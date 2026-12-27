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
    NAME_arg_N     the scalar argument N; it can only be written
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
With add_kernel(..., window="P") the load of P, whose rows have to be of more than 32 bits, can also make a row of each pixel of an
image, with the bytes of that pixel at the row's end and those before it in the line in front of them, a byte a cycle:
    NAME_dma_P_window  the bytes of a pixel, 1 to 7, or 0 for a plain copy; + the byte around the image << 8; + its lines << 16
    NAME_dma_P_line    the bytes to put before a line; + those and the line's << 10; + those and the ones to put behind it << 20
P_base may then be any address, and P_load has the bytes of the image, whose lines have no gaps, + P_base % 4.
With add_kernel(..., dma=..., overlap="P"), for a kernel that writes the memory P only and reads the others only, the copies for the runs
before and after go on while the kernel runs. The CPU has no access to the kernel's memories then, nor does it load P or store others, and
    NAME_ready         is 1 when the registers may be written for the next run, which NAME_start then puts in line
    NAME_status        is not 0 when all runs are finished and stored; 2 or 3 if one had an error since this was last read so
    NAME_cycles        counts on over all runs
    NAME_dma_M_at      is where in the kernel's memory M the copy goes or comes from, in words of 32 bits
    NAME_dma_wait      0: load while the run before may go on, 1: not before it is finished, 2: nor before its output is stored
A run begins when it is loaded, the one before is finished and the output of the one before that is stored. So what a run loads or writes
has to be somewhere else than what the run before it uses, or dma_wait not 0.
With add_kernel(..., overlap="P", into="Q"), where the kernel writes P 32 bits at a time and Q has rows of 32 bits or more, a run can write into Q instead of
P, for a run after it to read:
    NAME_dma_P_into    0: the run writes P; else 1 + twice the place in Q, in words of 32 bits, where P's begin. Behind Q's end is its start.
The run after it may load nothing into Q, for the copier has the same way in.
With add_kernel(..., overlap="P", nibbles="Q"), where the kernel reads Q, whose rows are of 64 bits or more, the load of Q can be of numbers of 4 bits:
    NAME_dma_Q_nibbles 1: each 4 bits, the low ones of a byte first, become a byte with the same value from -8 to 7, 8 of them a cycle. Q_load has
                       the bytes in the SoC's memory, half of those in Q, and Q_at has to be even
With dma="sdram" too, the copier can write the registers of the runs itself, from a list in main_ram, so that the CPU does not read that
from the SDRAM while the copies go on (each of its reads holds them up for about 10 cycles):
    NAME_list_base     where the list begins, in words of 32 bits: for each run pairs of a register's address, as the CPU has it, and its
                       value, that of NAME_start among them, and last a pair of -1 and how many pairs the next run has, 0 after the last
    NAME_list_pairs    how many pairs the first run has; writing it begins the list
The copier reads a run's pairs when the run before has begun, and writes them where the CPU's writes go, in the cycles between those.
NAME_status stays 0 until the list's last run is stored.
A CPU with a data cache does not see what a store changed until it flushes that cache (`flush_cpu_dcache()`).
"""
import os
import re
import subprocess

from migen.genlib.fsm import FSM, NextState, NextValue
from migen import (Cat, If, Instance, ClockSignal, ResetInserter, ResetSignal, Memory, NO_CHANGE, READ_FIRST, Signal, Mux, Array, log2_int,
                   Replicate)
from litex.build.yosys_wrapper import YosysWrapper
from litex.gen import LiteXModule
from litex.soc.interconnect import stream, wishbone
from litex.soc.interconnect.csr import CSR, CSRStatus, CSRStorage
from litex.soc.interconnect.csr_eventmanager import EventManager, EventSourcePulse
from litex.soc.integration.soc import SoCRegion

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class KernelRAM(LiteXModule):
    """The RAM of one memory port. The kernel has it while `running` is high, the copier (`dma_adr`, a word of 32 bits,
    `dma_we` and `dma_dat_w`, or the whole row with `dma_row_we` and `dma_row`; what it reads is `bus.dat_r`) while `dma` is, and
    the bus otherwise. The port reads `width`
    bits at one of `depth` addresses, the first `used` of which exist, and has a write enable for each of the `lanes` elements
    in them."""

    def __init__(self, depth, width, running, lanes=1, used=None):
        if width not in (8, 16, 32, 64, 128, 256, 512):
            raise ValueError(f"veryl_litex: a memory port of {width} bits")
        row = max(width, 32)
        rows = max(((used or depth) * width + row - 1) // row, 1)
        self.size = rows * row // 8
        self.bus = bus = wishbone.Interface(data_width=32, address_width=32, addressing="word")
        self.addr, self.rdata = Signal(max=max(depth, 2)), Signal(width)
        self.we, self.wdata = Signal(lanes), Signal(width)
        self.dma, self.dma_adr, self.dma_we, self.dma_dat_w = Signal(), Signal(30), Signal(), Signal(32)
        self.dma_row_we, self.dma_row = Signal(), Signal(row)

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
                If(self.dma_row_we, data.eq(self.dma_row), enable.eq(2**len(enable) - 1)),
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


class OverlapRAM(LiteXModule):
    """KernelRAM's for overlapping runs: a port to write and one to read, one for the kernel, which only writes if `written`, else only
    reads, and the other for the copier. There is no access from the bus."""

    def __init__(self, depth, width, lanes=1, used=None, written=False, nibbles=False):
        if width not in (8, 16, 32, 64, 128, 256, 512):
            raise ValueError(f"veryl_litex: a memory port of {width} bits")
        row = max(width, 32)
        per_row, words = row // width, row // 32
        rows = max(((used or depth) * width + row - 1) // row, 1)
        self.size = rows * row // 8
        self.addr, self.rdata = Signal(max=max(depth, 2)), Signal(width)
        self.we, self.wdata, self.elsewhere = Signal(lanes), Signal(width), Signal() # elsewhere: what the kernel writes is for another memory
        self.dma_adr, self.dma_we, self.dma_dat_w, self.dma_dat_r = Signal(30), Signal(), Signal(32), Signal(32)
        self.dma_row_we, self.dma_row = Signal(), Signal(row)
        self.nibbles = Signal() # with `nibbles`: the copier's word has 8 numbers of 4 bits, which go into this word and the next
        # The kernel's way in where another memory's writes can go here: while `into` is high it has the port to write, not the copier.
        self.into, self.into_adr, self.into_we, self.into_dat_w = Signal(), Signal(30), Signal(), Signal(32)

        # # #

        col_bits, word_bits = log2_int(per_row), log2_int(words)
        column, word = Signal(max=max(per_row, 2)), Signal(max=max(words, 2)) # the kernel's element in the row, and the copier's word
        column_read, word_read = Signal.like(column), Signal.like(word)
        of_kernel, of_copier = Signal(max=max(rows, 2)), Signal(max=max(rows, 2)) # rows
        data, enable, row_read = Signal(row), Signal(row // 8), Signal(row)
        copier_adr = Mux(self.into, self.into_adr, self.dma_adr)
        self.comb += [
            column.eq(self.addr[:col_bits] if col_bits else 0), of_kernel.eq(self.addr[col_bits:]),
            word.eq(copier_adr[:word_bits] if word_bits else 0), of_copier.eq(copier_adr[word_bits:]),
        ]
        self.sync += [column_read.eq(column), word_read.eq(word)]
        if written:
            self.comb += [
                data.eq(Replicate(self.wdata, per_row)),
                enable.eq(Cat(*[Replicate(self.we[i] & ~self.elsewhere, width // lanes // 8) for i in range(lanes)]) << (column * (width // 8))),
                self.dma_dat_r.eq(Array(row_read[i * 32:(i + 1) * 32] for i in range(words))[word_read]),
            ]
        else:
            self.comb += [
                If(self.dma_row_we, data.eq(self.dma_row), enable.eq(2**len(enable) - 1),
                ).Else(
                    data.eq(Replicate(Mux(self.into, self.into_dat_w, self.dma_dat_w), words)),
                    enable.eq(Replicate(Mux(self.into, self.into_we, self.dma_we), 4) << (word * 4)),
                    *([If(self.nibbles,
                        data.eq(Replicate(Cat(*[Cat(self.dma_dat_w[i:i + 4], Replicate(self.dma_dat_w[i + 3], 4)) for i in range(0, 32, 4)]), words // 2)),
                        enable.eq(Replicate(self.dma_we, 8) << (word[1:] * 8)),
                    )] if nibbles else []),
                ),
                self.rdata.eq(Array(row_read[i * width:(i + 1) * width] for i in range(per_row))[column_read]),
            ]
        # As in KernelRAM, but what the copier writes a word at a time is in memories of 32 bits if they have 512 rows or less: a block RAM
        # holds that many of them, and of 16 bits only half as much as it could.
        piece = 32 if not written and rows <= 512 else 16
        for low in range(0, row, piece):
            memory = Memory(piece, rows)
            write, read = memory.get_port(write_capable=True, we_granularity=8 if written else 0, mode=NO_CHANGE), memory.get_port(mode=READ_FIRST)
            self.specials += memory, write, read
            self.comb += [
                write.adr.eq(of_kernel if written else of_copier), read.adr.eq(of_copier if written else of_kernel),
                write.dat_w.eq(data[low:low + piece]), write.we.eq(enable[low // 8:low // 8 + 2] if written else enable[low // 8]),
                row_read[low:low + piece].eq(read.dat_r),
            ]


class VerylKernel(LiteXModule):
    """The kernel in the file `veryl`, compiled to SystemVerilog in `build_dir`. With `dma`, `dma_bus` is the bus master
    of its copies; with `port`, a 32-bit LiteDRAMNativePort whose memory is `region` of the bus, they go there instead."""

    def __init__(self, platform, veryl, build_dir, dma=False, port=None, region=None, strided=(), window=None, overlap=None, into=None, nibbles=None):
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
        go = Signal() # with `overlap`: the kernel starts a cycle later
        if overlap and (not dma or f"o_{overlap}_we" not in ports or "o_result" in ports):
            raise ValueError(f"veryl_litex: no overlap={overlap}, which is not a memory with copies, or {name} returns something")
        result = None
        if "o_result" in ports:
            result = Signal(ports["o_result"][2])
            self.result = CSRStatus(len(result), description="What the kernel returned.")
            wires["o_o_result"] = result
        for scalar in scalars:
            # An argument. Not CSRStorage: reading them back costs hundreds of LUTs where there are many.
            csr = CSR(ports[scalar][2], name=f"arg_{scalar.removeprefix('i_')}")
            setattr(self, csr.name, csr)
            wires[f"i_{scalar}"] = written = Signal(ports[scalar][2])
            self.sync += If(csr.re, written.eq(csr.r))
            if overlap: # what the run has while the CPU writes the next one's
                wires[f"i_{scalar}"] = taken = Signal.like(written)
                self.sync += If(go, taken.eq(written))
        self.rams = {}
        bases, loads, stores, mores, strides, places = [], [], [], [], [], []
        for m in memories:
            depth, lanes = 1 << ports[f"o_{m}_addr"][2], ports[f"o_{m}_we"][2]
            used = elements.get(m, depth * lanes) // lanes
            ram = OverlapRAM(depth, ports[f"i_{m}_rdata"][2], lanes, used, m == overlap, m == nibbles) if overlap else \
                KernelRAM(depth, ports[f"i_{m}_rdata"][2], running, lanes, used)
            setattr(self, f"ram_{m}", ram)
            self.rams[m] = ram
            wires.update({f"o_o_{m}_addr": ram.addr, f"i_i_{m}_rdata": ram.rdata, f"o_o_{m}_we": ram.we, f"o_o_{m}_wdata": ram.wdata})
            for what, values, bits in (("base", bases, 30), ("load", loads, ram.size.bit_length()), ("store", stores, ram.size.bit_length()),
                                       ("more", mores, 12), ("stride", strides, 30),
                                       ("at", places, log2_int(ram.size // 4, False))):
                if not dma:
                    break
                if what == "at" and not overlap or overlap and what == ("load" if m == overlap else "store"):
                    values.append(0)
                    continue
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

        if window and (not dma or window not in memories or len(self.rams[window].dma_row) == 32):
            raise ValueError(f"veryl_litex: no window for {window}, which is not a memory with copies and rows of 64 bits or more")

        if into:
            if not overlap or into == overlap or into not in memories or ports[f"o_{overlap}_wdata"][2] != 32:
                raise ValueError(f"veryl_litex: no into={into}, which is not a memory with copies, or {name} does not write 32 bits at a time")
            place_into, now_into = Signal(31), Signal(31)
            csr = CSR(32, name=f"dma_{overlap}_into")
            setattr(self, csr.name, csr)
            source, target = self.rams[overlap], self.rams[into]
            self.sync += [If(csr.re, place_into.eq(csr.r)), If(go, now_into.eq(place_into))]
            self.comb += [
                target.into.eq(now_into[0]), target.into_adr.eq(now_into[1:] + source.addr), target.into_we.eq(source.we[0]),
                target.into_dat_w.eq(source.wdata), source.elsewhere.eq(now_into[0]),
            ]
        if overlap: # what to store after the run and what is being stored; as a last place in the lists, for the copier
            stored_from = memories.index(overlap)
            of_run, of_store = [], []
            for values in (bases, stores, mores, strides, places):
                if isinstance(values[stored_from], int): # no such register
                    of_run.append(0)
                    of_store.append(0)
                    continue
                run, store_ = Signal.like(values[stored_from]), Signal.like(values[stored_from])
                self.sync += If(go, run.eq(values[stored_from]))
                of_run.append(run)
                of_store.append(store_)
            wait = CSR(2, name="dma_wait")
            self.dma_wait = wait
            waits = Signal(2)
            self.sync += If(wait.re, waits.eq(wait.r))
            for values, last_one in zip((bases, loads, stores, mores, strides, places), (of_store[0], of_store[1], *of_store[1:])):
                values.append(last_one)
        # Copy in, run, copy out. `turn` is the memory port a copy is at, `word` the word of 32 bits in it, `address` that
        # word's in the SoC's memory and `left` the bytes still to go.
        count = len(memories) if dma else 0
        size = max(ram.size for ram in self.rams.values()) if memories else 4
        turn, word, left = Signal(max=max(count + 1, 2)), Signal(max=size // 4 + 1), Signal(max=size + 1)
        base, load, store, address = Signal(30), Signal.like(left), Signal.like(left), Signal(30)
        # `block` is where the block began that the copy is in, `blocks` how many there are after it.
        more, stride, block, next_block, blocks = Signal(12), Signal(30), Signal(30), Signal(30), Signal(12)
        place = Signal.like(word)
        self.comb += [now.eq(Array(csrs + [0])[turn]) for now, csrs in
                      ((base, bases), (load, loads), (store, stores), (more, mores), (stride, strides), (place, places))]
        self.comb += next_block.eq(block + stride)
        last = Signal()
        self.fsm = fsm = FSM(reset_state="IDLE")
        copying, storing = Signal(), Signal()
        loaded, stored, loaded_word = Signal(), Signal(), Signal(32) # a word came for the RAM, or the RAM's word went
        store_word, store_bytes = Signal(32), Signal(4)
        self.comb += [
            last.eq(left <= 4),
            store_word.eq(self.rams[overlap].dma_dat_r if overlap else Array([ram.bus.dat_r for ram in self.rams.values()] + [0])[turn]),
            store_bytes.eq(Mux(left < 4, Array([0, 1, 3, 7])[left[:2]], 15)),
        ]
        if not overlap:
            self.comb += [
                self.ev.done.trigger.eq(fsm.ongoing("FINISH")),
                running.eq(fsm.ongoing("START") | fsm.ongoing("RUN")),
                start.eq(fsm.ongoing("START")),
            ]
        # The words of an image go to `words` instead of the RAM. From there `rows` takes a byte a cycle, while the FSM may already be
        # at the next copy. `room`: there is place for the words asked for and one more.
        windowed, rows_busy, row_write, room = Signal(), Signal(), Signal(), Signal(reset=1)
        if window:
            registers = [CSR(32, name=f"dma_{window}_{what}") for what in ("window", "line")]
            for csr in registers:
                setattr(self, csr.name, csr)
            pixel, fill, lines = Signal(3), Signal(8), Signal(12)
            begin, end, total = Signal(10), Signal(10), Signal(10)
            skip = Signal(2)
            base_csr = getattr(self, f"dma_{window}_base")
            self.words = words = ResetInserter()(stream.SyncFIFO([("data", 32)], 16))
            row, at = Signal(len(self.rams[window].dma_row)), Signal(10) # the last bytes; the next one's place in the line
            byte, of_pixel, line, index = Signal(2), Signal(3), Signal(12), Signal(30)
            take, inner, row_index = Signal(), Signal(), Signal(30)
            ram = self.rams[window]
            here = turn == memories.index(window)
            self.comb += [
                windowed.eq(here & (pixel != 0)),
                inner.eq((at >= begin) & (at < end)),
                take.eq(rows_busy & (~inner | words.source.valid)),
                words.source.ready.eq(take & inner & (byte == 3)),
                words.reset.eq(fsm.ongoing("IDLE")),
                words.sink.valid.eq(loaded & windowed), words.sink.data.eq(loaded_word),
                ram.dma_row_we.eq(row_write), ram.dma_row.eq(row),
            ]
            self.sync += [
                If(registers[0].re, Cat(pixel, Signal(5), fill, lines).eq(registers[0].r)),
                If(registers[1].re, Cat(begin, end, total).eq(registers[1].r)),
                If(base_csr.re, skip.eq(base_csr.r[:2])),
                row_write.eq(0),
                If(take,
                    row.eq(Cat(row[8:], Mux(inner, Array(words.source.data[i * 8:i * 8 + 8] for i in range(4))[byte], fill))),
                    If(inner, byte.eq(byte + 1)),
                    of_pixel.eq(of_pixel + 1),
                    If(of_pixel + 1 == pixel, of_pixel.eq(0), row_write.eq(1), row_index.eq(index), index.eq(index + 1)),
                    at.eq(at + 1),
                    If(at + 1 == total,
                        at.eq(0), line.eq(line - 1),
                        If(line == 1, rows_busy.eq(0)),
                    ),
                ),
                If(fsm.ongoing("LOAD-NEXT") & windowed & (load != 0),
                    rows_busy.eq(1), byte.eq(skip), of_pixel.eq(0), index.eq(place >> log2_int(len(row) // 32)), at.eq(0), line.eq(lines),
                ),
                If(fsm.ongoing("IDLE"), rows_busy.eq(0), row_write.eq(0)),
            ]
            row_words = log2_int(len(row) // 32)
        halves, halved = Signal(), Signal() # the run's; the copy's
        if nibbles:
            if not overlap or nibbles == overlap or nibbles not in memories or len(self.rams[nibbles].dma_row) == 32:
                raise ValueError(f"veryl_litex: no nibbles={nibbles}, which is not a memory with loads and rows of 64 bits or more")
            csr = CSR(1, name=f"dma_{nibbles}_nibbles")
            setattr(self, csr.name, csr)
            self.sync += If(csr.re, halves.eq(csr.r))
        for i, (m, ram) in enumerate(self.rams.items()):
            adr = Mux(stored, word + 1, word)
            if m == window:
                adr = Mux(row_write, row_index << row_words, adr)
            if overlap:
                self.comb += [ram.dma_adr.eq(adr), ram.dma_dat_w.eq(loaded_word), ram.dma_we.eq(loaded & (turn == i) & ~windowed)]
                if m == nibbles:
                    self.comb += [halved.eq(halves & (turn == i)), ram.nibbles.eq(halves)]
                continue
            self.comb += [
                ram.dma.eq(~fsm.ongoing("IDLE") & ~running),
                # What a store sends next has to be read while this word goes.
                ram.dma_adr.eq(adr),
                ram.dma_dat_w.eq(loaded_word),
                ram.dma_we.eq(loaded & (turn == i) & ~windowed),
                # The CPU's bus never waits for the kernel: an access while it has the RAM would, so that is an error.
                ram.bus.err.eq(ram.bus.cyc & ram.bus.stb & (running | ram.dma)),
            ]
        if overlap:
            pending, loaded_all, busy, ran, to_store = Signal(), Signal(), Signal(), Signal(), Signal() # `ran`: the kernel is through, but busy
            failed, any_run, active, told, was_active, store_done, load_done, bus_failed = [Signal() for _ in range(8)]
            failure = Signal(2)
            # The registers of the runs can come from a list in the SDRAM, which the copier reads when the last run it wrote has begun.
            list_at, list_pairs, listed, list_go = Signal(30), Signal(12), Signal(), Signal()
            list_second, list_adr, listing = Signal(), Signal(16), Signal()
            if port is not None:
                # list_base: where a list of register writes begins in the SDRAM, in words: pairs of an address and a value for each run,
                # its `start` among them, and last a pair of -1 and how many pairs the next run has, 0 after the last.
                # list_pairs: how many pairs the first run has. Writing it begins the list.
                self.list_base, self.list_pairs = CSR(30, name="list_base"), CSR(12, name="list_pairs")
                # A write for the registers: it is taken before the next one is read, as the CPU's bridge has no two cycles in a row.
                self.write_valid, self.write_adr, self.write_dat, self.write_ready = Signal(), Signal(14), Signal(32), Signal()
                self.comb += list_go.eq((list_pairs != 0) & ~listed & ~pending)
                self.sync += [
                    If(self.list_base.re, list_at.eq(self.list_base.r)),
                    If(self.list_pairs.re, list_pairs.eq(self.list_pairs.r)),
                    If(go, listed.eq(0)),
                    If(self.write_ready, self.write_valid.eq(0)),
                    If(listing & loaded,
                        list_second.eq(~list_second),
                        If(~list_second, list_adr.eq(loaded_word)).Elif(list_adr[0], list_pairs.eq(loaded_word))
                        .Else(self.write_valid.eq(1), self.write_adr.eq(list_adr[2:]), self.write_dat.eq(loaded_word)),
                    ),
                ]
            free = (~busy & ((waits != 2) | ~to_store)) | (waits == 0)
            self.ready = CSRStatus(description="The registers may be written for the next run.")
            self.comb += [
                self.ready.status.eq(~pending),
                go.eq(loaded_all & ~busy),
                active.eq(pending | busy | to_store | listed | (list_pairs != 0)),
                self.status.status.eq(Mux(active, 0, Mux(failure != 0, failure, any_run))),
                self.ev.done.trigger.eq(was_active & ~active),
            ]
            self.sync += [
                was_active.eq(active), start.eq(go),
                If(self.start.re & self.start.storage, pending.eq(1), any_run.eq(1), If(told, failure.eq(0), told.eq(0))),
                If(self.status.we & ~active, told.eq(1)), # until then an error stays, however many runs begin
                If(load_done, loaded_all.eq(1)),
                If(go, loaded_all.eq(0), pending.eq(0), busy.eq(1)),
                If(start, running.eq(1)),
                If(running, self.cycles.status.eq(self.cycles.status + 1), If(done | error, running.eq(0), ran.eq(1))),
                If(running & error, failure.eq(2), failed.eq(1)),
                If(ran & ~to_store, # the store before is through
                    ran.eq(0), busy.eq(0), failed.eq(0), to_store.eq((of_run[1] != 0) & ~failed),
                    *[there.eq(here_) for there, here_ in zip(of_store, of_run) if isinstance(there, Signal)],
                ),
                If(store_done, to_store.eq(0)),
                If(bus_failed, failure.eq(3)),
            ]
            next_copy = If(pending & ~loaded_all & free, NextValue(turn, 0), NextState("LOAD-NEXT"))
            if port is not None:
                next_copy = next_copy.Elif(list_go,
                    NextValue(turn, count), NextValue(address, list_at), NextValue(blocks, 0), NextValue(left, list_pairs << 3),
                    NextValue(listed, 1), NextValue(list_second, 0),
                    NextState("LIST"),
                )
            fsm.act("IDLE", next_copy.Elif(to_store, NextValue(turn, count), NextState("STORE-NEXT")))
        else:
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
                If(~rows_busy & ~row_write, *([load_done.eq(1), NextState("IDLE")] if overlap else [NextState("START")])),
            ).Elif(load == 0,
                NextValue(turn, turn + 1),
            ).Else(
                NextValue(word, place),
                NextValue(address, base),
                NextValue(block, base),
                NextValue(blocks, more),
                NextValue(left, load),
                NextState("LOAD"),
            ),
        )
        if not overlap:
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
            If((turn == count) & (overlap is None),
                *([NextValue(self.status.status, 1), NextState("FINISH")] if not overlap else []),
            ).Elif(store == 0,
                NextValue(turn, turn + 1),
            ).Else(
                NextValue(word, place),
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
        if overlap: # the runs go on, but the status says so in the end
            bus_error = [bus_failed.eq(1), If(storing, store_done.eq(1)).Else(load_done.eq(1)), NextState("IDLE")]
        if port is None:
            self.comb += [
                bus.adr.eq(address), bus.dat_w.eq(store_word), bus.sel.eq(Mux(storing, store_bytes, 15)), bus.we.eq(storing),
                bus.cyc.eq(copying & (room | storing)), bus.stb.eq(copying & (room | storing)), loaded_word.eq(bus.dat_r),
                loaded.eq(copying & ~storing & bus.ack), stored.eq(storing & bus.ack),
            ]
            if window:
                self.comb += room.eq(~windowed | words.sink.ready)

            def step(following):
                return If(bus.ack,
                    NextValue(word, word + (Mux(halved, 2, 1) if nibbles else 1)), *advance(),
                    If(last & (blocks == 0), NextValue(turn, turn + 1), NextState(following)),
                ).Elif(bus.err, *bus_error)
        else:
            # A request a cycle. What it reads comes later, in order, and cannot be held up: the RAM always takes it. What
            # it writes is taken later: it waits in `data`, deeper than a bank's queue of requests so that this seldom fills.
            # The requests go through registers, for `ready` too: the controller has it late in a cycle, and the next address of the RAM depends on it.
            self.data = data = stream.SyncFIFO([("data", 32), ("we", 4)], 16)
            self.requests = requests = stream.Buffer([("we", 1), ("addr", len(port.cmd.addr))], pipe_valid=True, pipe_ready=True)
            inside, asked, waiting = Signal(), Signal(), Signal(max=size // 4 + 1) # words asked for that did not come yet
            size_bits = log2_int(region.size // 4)
            self.comb += [
                inside.eq(address[size_bits:] == region.origin // 4 >> size_bits),
                requests.sink.valid.eq(copying & inside & (left != 0) & Mux(storing, data.sink.ready, room)),
                requests.sink.we.eq(storing), requests.sink.addr.eq(address), requests.sink.last.eq(last),
                asked.eq(requests.sink.valid & requests.sink.ready),
                requests.source.connect(port.cmd),
                stored.eq(storing & asked), loaded.eq(port.rdata.valid), loaded_word.eq(port.rdata.data),
                port.rdata.ready.eq(1),
                data.sink.valid.eq(stored), data.sink.data.eq(store_word), data.sink.we.eq(store_bytes),
                port.wdata.valid.eq(data.source.valid), port.wdata.data.eq(data.source.data), port.wdata.we.eq(data.source.we),
                data.source.ready.eq(port.wdata.ready),
            ]
            self.sync += waiting.eq(waiting + (asked & ~storing) - loaded)
            if window: # a cycle late, by a word at most, which has a place as well
                self.sync += room.eq(~windowed | (waiting + words.level < 14))

            def step(following):
                return [
                    If(asked, *advance()),
                    If(stored | loaded, NextValue(word, word + (Mux(halved, 2, 1) if nibbles else 1))),
                    If((waiting == 0) & ~data.source.valid,
                        If(left == 0, NextValue(turn, turn + 1), NextState(following)).Elif(~inside, *bus_error),
                    ),
                ]
        fsm.act("LOAD", copying.eq(1), step("LOAD-NEXT"))
        if overlap and port is not None:
            fsm.act("LIST", copying.eq(1), listing.eq(1),
                If(asked, *advance()),
                If(waiting == 0,
                    If(left == 0, NextValue(list_at, address), NextState("LISTED")).Elif(~inside, bus_failed.eq(1), NextValue(list_pairs, 0), NextValue(listed, 0), NextState("IDLE")),
                ),
            )
        if overlap and port is not None:
            fsm.act("LISTED", If(pending, NextState("IDLE"))) # the run's `start` has to be in its list
        fsm.act("STORE", copying.eq(1), storing.eq(1), step("STORED" if overlap else "STORE-NEXT"))
        if overlap:
            fsm.act("STORED", store_done.eq(1), NextState("IDLE"))
        else:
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


def add_kernel(soc, veryl, build_dir="build/kernels", dma=False, strided=(), window=None, overlap=None, into=None, nibbles=None):
    """Put the kernel in the SoC: its CSRs under its name, each memory port as a bus region NAME_PORT, if the SoC has
    interrupts its event as the interrupt NAME, and with `dma` its copier as the bus master NAME_dma or, if that is "sdram", as
    a port of soc.sdram. `strided` are the memory ports whose copies can be of several blocks,
    `window` is the one that can be loaded with the rows of an image, `overlap` the one the kernel writes, for runs that overlap,
    `into` one that it can write instead, and `nibbles` one that can be loaded with numbers of 4 bits."""
    port = region = None
    if dma == "sdram":
        region = soc.bus.regions["main_ram"]
        if hasattr(soc, "l2_cache"):
            raise ValueError('veryl_litex: dma="sdram" in a SoC with an L2 cache; use add_sdram(l2_cache_size=0)')
        if soc.sdram.crossbar.controller.data_width != 32 or region.origin % region.size:
            raise ValueError('veryl_litex: dma="sdram" needs an SDRAM of 32 bits a cycle, at a multiple of its size')
        port = soc.sdram.crossbar.get_port()
    kernel = VerylKernel(soc.platform, veryl, build_dir, dma, port, region, strided, window, overlap, into, nibbles)
    soc.add_module(name=kernel.kernel, module=kernel)
    if hasattr(kernel, "write_valid"): # the copier's register writes go where the CPU's do, in the cycles between those
        add_csr_bridge = soc.add_csr_bridge
        def with_writes(*args, **kwargs): # LiteX makes the CPU's bridge when the SoC is complete
            add_csr_bridge(*args, **kwargs)
            (key, cpu), = soc.csr.masters.items()
            both = type(cpu).like(cpu)
            soc.comb += [
                kernel.write_ready.eq(kernel.write_valid & ~(cpu.re | cpu.we)), cpu.dat_r.eq(both.dat_r),
                If(kernel.write_ready, both.adr.eq(kernel.write_adr), both.dat_w.eq(kernel.write_dat), both.we.eq(1))
                .Else(both.adr.eq(cpu.adr), both.dat_w.eq(cpu.dat_w), both.we.eq(cpu.we), both.re.eq(cpu.re)),
            ]
            soc.csr.masters[key] = both
        soc.add_csr_bridge = with_writes
    if dma and port is None:
        soc.bus.add_master(name=f"{kernel.kernel}_dma", master=kernel.dma_bus)
    if soc.irq.enabled:
        soc.irq.add(kernel.kernel, use_loc_if_exists=True)
    for m, ram in kernel.rams.items() if not overlap else ():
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
