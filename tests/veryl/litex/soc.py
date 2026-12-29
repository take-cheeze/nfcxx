"""The SoC of tests/veryl/litex/run.sh, with the kernels given as KERNEL.veryl files; dma:KERNEL.veryl for one that copies
by itself over the bus, sdram:KERNEL.veryl for one that does over a port to the SDRAM (not in `sim`; the SoC has no L2 then).
    soc.py sim DIR KERNEL...     no CPU: the bus and the kernels' interrupts are on the pins, for sim.cpp. 4 KiB of memory.
                                 Writes DIR/soc.v and DIR/map.h
    soc.py cpu DIR KERNEL...     the board's SoC for Verilator: VexRiscv, BIOS and a model of the SDRAM, for cpu.cpp
    soc.py board DIR KERNEL...   LiteX's own Tang Nano 20K SoC (VexRiscv, SDRAM, BIOS), built with the open tools
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
from litex.build.generic_platform import Pins, Subsignal
from litex.build.gowin.platform import GowinPlatform
from litex.soc.integration import export
from litex.soc.integration.builder import Builder
from litex.soc.integration.soc import SoCIORegion, SoCRegion
from litex.soc.integration.soc_core import SoCMini
from litex.soc.interconnect import wishbone
from migen import Cat, ClockDomain, ClockSignal, If, Signal
from veryl_litex import add_kernel, registers_in_pads

kind, out, *kernels = sys.argv[1:]
sram = int(os.environ.get("SRAM", "0x2000"), 0)
variant = os.environ.get("CPU_VARIANT", "standard")
direct = any(kernel.startswith("sdram:") for kernel in kernels)
if kind == "board":
    from litex_boards.targets import sipeed_tang_nano_20k as target
    # LiteX gives this board's SDRAM the inverted clock. What is read then has half a cycle to arrive, of which the SDRAM itself needs about 6 ns.
    # At 66 MHz that was too little, but only while the kernel's multipliers were busy too. Here the clock is 7/8 of a cycle late and the data is
    # taken a cycle later, so that it has 9/8 of a cycle, and what is written 7/8 before and 1/8 after the clock. A write also waits a cycle
    # longer after a read, for the SDRAM to leave the pins (cwl).
    class CRG(target._CRG):
        def __init__(self, platform, sys_clk_freq, **kwargs):
            super().__init__(platform, sys_clk_freq, **kwargs)
            self.cd_sdram = ClockDomain(reset_less=True)
            self.pll.create_clkout(self.cd_sdram, sys_clk_freq, phase=315, with_reset=False)
    class PHY(target.GENSDRPHY):
        def __init__(self, pads, sys_clk_freq):
            super().__init__(pads, sys_clk_freq, cl=3) # for its read_latency, one more than for 2
            self.settings.cl, self.settings.cwl = 2, 1
    target._CRG, target.GENSDRPHY, ddr_output = CRG, PHY, target.DDROutput
    target.DDROutput = lambda i1, i2, o, clk: ddr_output(1, 0, o, ClockSignal("sdram"))
    BaseSoC = target.BaseSoC
    if direct:
        class BaseSoC(BaseSoC):
            def add_sdram(self, *args, **kwargs):
                super().add_sdram(*args, **{**kwargs, "l2_cache_size": 0})
    soc = BaseSoC(toolchain="apicula", with_led_chaser=False, with_buttons=False, integrated_rom_size=0x20000, integrated_sram_size=sram,
                  sys_clk_freq=int(float(os.environ.get("CLOCK", "48")) * 1e6), cpu_type=os.environ.get("CPU_TYPE", "vexriscv"), cpu_variant=variant)
    if "PADS" in os.environ:
        registers_in_pads(soc.platform, ["serial_tx", "serial_rx", "O_sdram_cke"])
elif kind == "cpu":
    from litedram.modules import M12L64322A
    from litedram.phy.model import SDRAMPHYModel
    from litex.soc.integration.soc_core import SoCCore
    pins = [("clk", 0, Pins(1)), ("rst", 0, Pins(1)), ("serial", 0, Subsignal("tx", Pins(1)), Subsignal("rx", Pins(1)))]
    platform = GowinPlatform("GW2AR-LV18QN88C8/I7", pins, devicename="GW2AR-18C", toolchain="apicula")
    soc = SoCCore(platform, clk_freq=int(48e6), cpu_type="vexriscv", cpu_variant=variant, integrated_rom_size=0x20000, integrated_sram_size=sram,
                  uart_baudrate=3000000)
    soc.cd_sys = ClockDomain()
    soc.comb += [soc.cd_sys.clk.eq(platform.request("clk")), soc.cd_sys.rst.eq(platform.request("rst"))]
    soc.sdrphy = SDRAMPHYModel(M12L64322A(48e6, "1:1"), data_width=32, clk_freq=48e6, init=[0])
    soc.add_sdram("sdram", phy=soc.sdrphy, module=M12L64322A(48e6, "1:1"), l2_cache_size=0 if direct else 128)
    soc.add_constant("ROM_BOOT_ADDRESS", 0x40000000)
    soc.add_constant("SDRAM_TEST_DISABLE")
    soc.add_constant("SERIAL_BOOT_DISABLE")
else:
    platform = GowinPlatform("GW2AR-LV18QN88C8/I7", [("clk", 0, Pins(1)), ("rst", 0, Pins(1))], devicename="GW2AR-18C", toolchain="apicula")
    soc = SoCMini(platform, clk_freq=int(1e6))
    soc.cd_sys = ClockDomain()
    soc.comb += [soc.cd_sys.clk.eq(platform.request("clk")), soc.cd_sys.rst.eq(platform.request("rst"))]
    bus = wishbone.Interface(data_width=32, address_width=32, addressing="word")
    platform.add_extension(bus.get_ios("wb"))
    soc.comb += bus.connect_to_pads(platform.request("wb"), mode="slave")
    soc.bus.add_master(name="pins", master=bus)
    soc.bus.io_regions = {"io": SoCIORegion(0x80000000, 0x80000000, cached=False)}
    soc.add_ram("main_ram", 0x40000000, 0x1000)
    refuses = wishbone.Interface(data_width=32, address_width=32, addressing="word") # LiteX acknowledges where there is nothing
    soc.comb += refuses.err.eq(refuses.cyc & refuses.stb)
    soc.bus.add_slave("refuses", refuses, SoCRegion(origin=0x50000000, size=0x1000, cached=False))
harts = int(os.environ.get("HARTS", "1"))
if harts == 2:
    # A second VexRiscv of the same variant (without caches, as `minimal`, so that the two see one memory), for harts.cpp: held in
    # reset until csr harts_run is written, it starts 4 KiB below the end of the 8 MiB of SDRAM. harts_lock is a lock of one
    # bit: a read takes it and says whether it was held already, a write of 0 gives it back.
    from litex.gen import LiteXModule
    from litex.soc.cores.cpu.vexriscv.core import VexRiscv
    from litex.soc.interconnect.csr import CSR, CSRStorage

    class Harts(LiteXModule):
        def __init__(self):
            self.run = CSRStorage(1)
            self.lock = CSR(1)
            held = Signal()
            self.comb += self.lock.w.eq(held)
            self.sync += If(self.lock.re, held.eq(self.lock.r)).Elif(self.lock.we, held.eq(1))

    soc.harts = Harts()
    soc.cpu1 = VexRiscv(soc.platform, variant)
    soc.cpu1.set_reset_address(0x407ff000)
    soc.comb += soc.cpu1.reset.eq(~soc.harts.run.storage)
    soc.bus.add_master(name="cpu1_bus0", master=soc.cpu1.ibus)
    soc.bus.add_master(name="cpu1_bus1", master=soc.cpu1.dbus)
registered = {"lite": ["cpu_bus1"], "minimal": ["cpu_bus0", "cpu_bus1"]}.get(variant, [])
for name in registered + (["cpu1_bus0", "cpu1_bus1"] if harts == 2 else []):
    # Without a data cache the bus's answer goes through the CPU to its next fetch in the same cycle, 17 to 19 ns with the bus's grant and
    # decoder before it. Here it is a cycle later, from registers. The minimal CPU has no cache for its instructions either, whose bus is the first.
    cpu, slow = soc.bus.masters[name], wishbone.Interface(data_width=32, address_width=32, addressing="word")
    answered = Signal()
    soc.comb += [getattr(slow, n).eq(getattr(cpu, n)) for n in ("adr", "dat_w", "sel", "we", "cti", "bte")]
    soc.comb += [slow.cyc.eq(cpu.cyc & ~answered), slow.stb.eq(cpu.stb & ~answered), answered.eq(cpu.ack | cpu.err)]
    soc.sync += [
        cpu.ack.eq(slow.cyc & slow.stb & slow.ack), cpu.err.eq(slow.cyc & slow.stb & slow.err),
        If(slow.ack, cpu.dat_r.eq(slow.dat_r)),
    ]
    soc.bus.masters[name] = slow
added, strided = [], {"conv": ("feature", "out")} # by the kernel's file
window, overlap = {"conv": "feature"}, {"conv": "out", "chain": "out"}
into = {"conv": "feature"} if os.environ.get("CONV") == "4" else {} # a write of the others is less than a word
for kernel in kernels:
    how, _, path = kernel.rpartition(":")
    name = os.path.basename(path).removesuffix(".veryl")
    added.append(add_kernel(soc, path, build_dir=f"{out}/kernels", dma={"": False, "dma": True}.get(how, how),
                            strided=strided.get(name, ()), window=window.get(name), overlap=overlap.get(name), into=into.get(name),
                            nibbles={"conv": "weight"}.get(name) if into else None))
if direct:
    soc.add_constant("COPIES_FROM_SDRAM") # for firmware.cpp
if kind == "sim":
    platform.add_extension([("irq", 0, Pins(len(added)))])
    soc.comb += platform.request("irq").eq(Cat(*[k.ev.irq for k in added]))
builder = Builder(soc, output_dir=out, compile_software=kind != "sim", compile_gateware=kind == "board")
if kind == "board":
    # The SDRAM's pins have no timing constraints: some placements fail the BIOS's memory test, and another seed helps.
    builder.build(build_name="soc", seed=int(os.environ.get("SEED", "1")))
else:
    builder.build(build_name="soc", run=False)
if kind == "sim":
    with open(f"{out}/map.h", "w") as f:
        for name, region in soc.bus.regions.items():
            f.write(f"#define {name.upper()}_BASE {region.origin:#x}\n")
        # LiteX's own header is for a CPU of the SoC; this takes its addresses, in both cases
        for name, address in re.findall(r"^#define CSR_(\w+)_ADDR \(CSR_BASE \+ (\w+)L\)", export.get_csr_header(soc.csr_regions, soc.constants), re.M):
            f.write(f"#define CSR_{name}_ADDR {soc.mem_map['csr'] + int(address, 16):#x}\n")
            f.write(f"#define csr_{name.lower()} {soc.mem_map['csr'] + int(address, 16):#x}\n")
        for i, k in enumerate(added):
            f.write(f"#define irq_{k.kernel} {i}\n")
