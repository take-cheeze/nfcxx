// For lines.rb.  lines ARCH PREFIX: reads one statement a line and says 1 for each that the assembler takes, else 0.
// lines names: the AVX-512 table's mnemonics.
#include "../../tools/qbe-as/qbe-as.h"
#include "../../tools/qbe-as/x86-avx512.h"
#include <cstring>
#include <iostream>

int main(int argc, char **argv) {
	std::ios::sync_with_stdio(false);
	if (argc == 2 && !strcmp(argv[1], "names")) {
		for (auto &x : qbeas::x86::VTable::get().t)
			std::cout << x.first << "\n";
		return 0;
	}
	if (argc != 3)
		return 2;
	std::string line, out, arch = argv[1];
	const bool macos = arch.substr(0, 6) == "macos-";
	if (macos)
		arch = arch.substr(6);
	while (std::getline(std::cin, line)) {
		Asm as;
		as.format = macos ? Format::MACHO : Format::ELF;
		as.arch = arch == "i386" ? Arch::I386 : arch == "arm64" ? Arch::ARM64 : arch == "riscv64" ? Arch::RISCV64 : Arch::X86_64;
		std::cout << as.assemble(argv[2] + ("\t" + line) + "\n", out) << "\n";
	}
}
