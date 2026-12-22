"""The SoC of tests/veryl/litex/run.sh, with the kernels given as KERNEL.veryl files.
    soc.py sim DIR KERNEL...     no CPU: the bus is on the pins, for sim.cpp. Writes DIR/soc.v and DIR/map.h
    soc.py board DIR KERNEL...   LiteX's own Tang Nano 20K SoC (VexRiscv, SDRAM, BIOS), built with the open tools
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../../scripts"))
from litex.build.generic_platform import Pins
from litex.build.gowin.platform import GowinPlatform
from litex.soc.integration.builder import Builder
from litex.soc.integration.soc import SoCIORegion
from litex.soc.integration.soc_core import SoCMini
from litex.soc.interconnect import wishbone
from migen import ClockDomain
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
for kernel in kernels:
    add_kernel(soc, kernel, build_dir=f"{out}/kernels")
builder = Builder(soc, output_dir=out, compile_software=kind == "board")
if kind == "board":
    builder.build(build_name="soc")
else:
    builder.build(build_name="soc", run=False)
    with open(f"{out}/map.h", "w") as f:
        for name, region in soc.bus.regions.items():
            f.write(f"#define {name.upper()}_BASE {region.origin:#x}\n")
        for name, region in soc.csr.regions.items():
            for i, csr in enumerate(region.obj if isinstance(region.obj, list) else []):
                f.write(f"#define CSR_{name.upper()}_{csr.name.upper()}_ADDR {region.origin + 4 * i:#x}\n")
