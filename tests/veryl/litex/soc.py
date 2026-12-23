"""The SoC of tests/veryl/litex/run.sh, with the kernels given as KERNEL.veryl files; dma:KERNEL.veryl for one that copies
by itself.
    soc.py sim DIR KERNEL...     no CPU: the bus and the kernels' interrupts are on the pins, for sim.cpp. 4 KiB of memory.
                                 Writes DIR/soc.v and DIR/map.h
    soc.py board DIR KERNEL...   LiteX's own Tang Nano 20K SoC (VexRiscv, SDRAM, BIOS), built with the open tools
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
from litex.build.generic_platform import Pins
from litex.build.gowin.platform import GowinPlatform
from litex.soc.integration import export
from litex.soc.integration.builder import Builder
from litex.soc.integration.soc import SoCIORegion
from litex.soc.integration.soc_core import SoCMini
from litex.soc.interconnect import wishbone
from migen import Cat, ClockDomain
from veryl_litex import add_kernel

kind, out, *kernels = sys.argv[1:]
if kind == "board":
    from litex_boards.targets.sipeed_tang_nano_20k import BaseSoC
    soc = BaseSoC(toolchain="apicula", with_led_chaser=False, with_buttons=False, integrated_rom_size=0x20000, integrated_sram_size=0x2000)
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
added = []
for kernel in kernels:
    added.append(add_kernel(soc, kernel.removeprefix("dma:"), build_dir=f"{out}/kernels", dma=kernel.startswith("dma:")))
if kind != "board":
    platform.add_extension([("irq", 0, Pins(len(added)))])
    soc.comb += platform.request("irq").eq(Cat(*[k.ev.irq for k in added]))
builder = Builder(soc, output_dir=out, compile_software=kind == "board")
if kind == "board":
    # The SDRAM's pins have no timing constraints: some placements fail the BIOS's memory test, and another seed helps.
    builder.build(build_name="soc", seed=int(os.environ.get("SEED", "1")))
else:
    builder.build(build_name="soc", run=False)
    with open(f"{out}/map.h", "w") as f:
        for name, region in soc.bus.regions.items():
            f.write(f"#define {name.upper()}_BASE {region.origin:#x}\n")
        # LiteX's own header is for a CPU of the SoC; this takes its addresses, in both cases
        for name, address in re.findall(r"^#define CSR_(\w+)_ADDR \(CSR_BASE \+ (\w+)L\)", export.get_csr_header(soc.csr_regions, soc.constants), re.M):
            f.write(f"#define CSR_{name}_ADDR {soc.mem_map['csr'] + int(address, 16):#x}\n")
            f.write(f"#define csr_{name.lower()} {soc.mem_map['csr'] + int(address, 16):#x}\n")
        for i, k in enumerate(added):
            f.write(f"#define irq_{k.kernel} {i}\n")
