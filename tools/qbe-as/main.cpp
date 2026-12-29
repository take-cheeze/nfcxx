// The command qbe-as (see qbe-as.h).
#include "qbe-as.h"
#include <cstdio>
#include <cstdlib>

int main(int argc, char **argv) {
	Asm as;
	std::string out = "a.out";
	as.rvc = true;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "-o" && i + 1 < argc)
			out = argv[++i];
		else if (a == "--64")
			as.arch = Arch::X86_64;
		else if (a == "--32")
			as.arch = Arch::I386;
		else if (a == "--arch=x86_64")
			as.arch = Arch::X86_64;
		else if (a == "--arch=i386")
			as.arch = Arch::I386;
		else if (a == "--arch=arm64")
			as.arch = Arch::ARM64;
		else if (a == "--arch=riscv64")
			as.arch = Arch::RISCV64;
		else if (a == "--arch=riscv32")
			as.arch = Arch::RISCV32;
		else if (a == "-mabi=ilp32" || a == "-mabi=ilp32f" || a == "-mabi=ilp32d")
			as.float_abi = a.back() == 'd' ? 4 : a.back() == 'f' ? 2 : 0;
		else if (a == "--format=elf")
			as.format = Format::ELF;
		else if (a == "--format=coff")
			as.format = Format::COFF;
		else if (a == "--format=macho")
			as.format = Format::MACHO;
		else if (a == "-mno-relax" || a == "-mrelax")
			as.rvc = a == "-mrelax";
		else if (a == "--noexecstack")
			as.noexecstack = true;
		else if (a == "-mrelax-relocations=no" || a == "-mrelax-relocations=yes")
			as.relax_relocs = a.back() == 's';
		else if (a == "--help") {
			puts("usage: qbe-as [--arch=x86_64|i386|arm64|riscv64|riscv32] [-mabi=ilp32|ilp32f|ilp32d] [--format=elf|coff|macho] [--noexecstack] [-mrelax-relocations=yes|no] [-mno-relax] -o FILE.o FILE.s");
			puts("-mno-relax: riscv64 without compressed instructions and linker relaxation");
			puts("Exit status 3: something in FILE.s or the options is not supported.");
			return 0;
		} else if ((a.size() > 1 && a[0] == '-') || !as.input.empty()) {
			fprintf(stderr, "qbe-as: argument not supported: %s\n", a.c_str());
			return 3;
		} else
			as.input = a;
	}
	if (as.format == Format::COFF && (as.arch != Arch::X86_64 || as.noexecstack)) {
		fprintf(stderr, "qbe-as: COFF objects are for x86_64 only, and have no --noexecstack\n");
		return 3;
	}
	if (as.format == Format::MACHO && ((as.arch != Arch::X86_64 && as.arch != Arch::ARM64) || as.noexecstack)) {
		fprintf(stderr, "qbe-as: Mach-O objects are for x86_64 and arm64 only, and have no --noexecstack\n");
		return 3;
	}
	if (as.input.empty()) {
		fprintf(stderr, "qbe-as: no input file\n");
		return 1;
	}
	FILE *f = as.input == "-" ? stdin : fopen(as.input.c_str(), "rb");
	if (!f) {
		perror(as.input.c_str());
		return 1;
	}
	std::string src;
	char buf[1 << 16];
	for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
		src.append(buf, n);
	if (ferror(f)) {
		perror(as.input.c_str());
		return 1;
	}
	std::string obj;
	if (!as.assemble(src, obj)) {
		fprintf(stderr, "%s\n", obj.c_str());
		return 3;
	}
	f = fopen(out.c_str(), "wb");
	bool ok = f && fwrite(obj.data(), 1, obj.size(), f) == obj.size();
	if (f && fclose(f) != 0)
		ok = false;
	if (!ok) {
		perror(out.c_str());
		return 1;
	}
	_Exit(0); // the tables need no freeing
}
