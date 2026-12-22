/* qbemir's ELF pieces (docs/notes/qbe-mir.md, "Debuggers" and "Inline asm"):

   - GDB's JIT interface (the GDB manual, "JIT Compilation Interface"): MIR's code is in no file a debugger can read, so
     a backtrace shows "??" for it and a breakpoint by name never resolves. Each batch of functions qbemir makes is
     described by a small ELF object in memory (a .text section at the code's address, SHT_NOBITS so the code is not
     copied, and a symbol per function) that is linked into __jit_debug_descriptor; a debugger stops in
     __jit_debug_register_code and reads it. Only when asked (qbemir_gdb_wanted): a run without a debugger pays nothing.

   - Assembly text in process: Path B turns an inline asm statement into a call of an out-of-line helper written as
     assembly (docs/notes/inline-asm.md), which reaches the IL as `# pathb-text BASE64` comments. MIR cannot read
     assembly, so the text is assembled by the system's (cc -c, the object kept in the code cache's directory when there
     is one) and the relocatable object loaded here: its sections copied into memory, its symbols resolved through
     qbemir's resolver (so a helper may name the IL's own data and functions), its relocations applied. */

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "qbemir-elf.h"

/* ---- GDB's JIT interface ---- */

/* the names and layout are the interface: GDB looks them up by name, and reads the descriptor when the breakpoint it
   puts on __jit_debug_register_code is hit. Weak, so that another JIT in the process (LLVM's) shares the one pair. */
struct jit_code_entry {
	struct jit_code_entry *next_entry, *prev_entry;
	const char *symfile_addr;
	uint64_t symfile_size;
};

struct jit_descriptor {
	uint32_t version;
	uint32_t action_flag;   /* 0 none, 1 register, 2 unregister */
	struct jit_code_entry *relevant_entry, *first_entry;
};

struct jit_descriptor __jit_debug_descriptor __attribute__((weak)) = {1, 0, 0, 0};

void __attribute__((weak, noinline, used))
__jit_debug_register_code(void)
{
	__asm__ volatile("" ::: "memory");   /* not folded away: the debugger's breakpoint is here */
}

static pthread_mutex_t jitlock = PTHREAD_MUTEX_INITIALIZER;

int
qbemir_gdb_wanted(void)
{
	static int wanted = -1;
	const char *e;
	char buf[4096];
	FILE *f;

	if (wanted >= 0)
		return wanted;
	if ((e = getenv("QBEMIR_GDB")) && *e)
		return wanted = *e != '0';
	/* a debugger that started the process (gdb --args qbemir-run ...) traces it from the beginning; one attached later
	   finds only what was registered after it came, so QBEMIR_GDB=1 is the way for that */
	wanted = 0;
	if ((f = fopen("/proc/self/status", "r"))) {
		while (fgets(buf, sizeof buf, f))
			if (strncmp(buf, "TracerPid:", 10) == 0) {
				wanted = atoi(buf + 10) != 0;
				break;
			}
		fclose(f);
	}
	return wanted;
}

typedef struct { unsigned char *b; size_t n, cap; } Buf;

static size_t
put(Buf *x, const void *p, size_t n)
{
	size_t at = x->n;
	if (x->n + n > x->cap) {
		x->cap = (x->n + n) * 2 + 256;
		x->b = realloc(x->b, x->cap);
		if (!x->b)
			abort();
	}
	if (p)
		memcpy(x->b + x->n, p, n);
	else
		memset(x->b + x->n, 0, n);
	x->n += n;
	return at;
}

static void
align(Buf *x, size_t a)
{
	while (x->n % a)
		put(x, "", 1);
}

/* the length of the .eh_frame entries at p, up to their zero word */
static size_t
framelen(const unsigned char *p)
{
	size_t n = 0;
	uint32_t l;
	for (;;) {
		memcpy(&l, p + n, 4);
		if (!l)
			return n;
		n += 4 + (size_t)l;
	}
}

static void u32(Buf *x, uint32_t v) { put(x, &v, 4); }
static void u64(Buf *x, uint64_t v) { put(x, &v, 8); }
static void u8(Buf *x, uint8_t v) { put(x, &v, 1); }
static void u16(Buf *x, uint16_t v) { put(x, &v, 2); }

static void
uleb(Buf *x, uint64_t v)
{
	do {
		uint8_t b = v & 0x7f;
		v >>= 7;
		u8(x, b | (v ? 0x80 : 0));
	} while (v);
}

static void
sleb(Buf *x, int64_t v)
{
	for (;;) {
		uint8_t b = v & 0x7f;
		v >>= 7;   /* (arithmetic) */
		if ((v == 0 && !(b & 0x40)) || (v == -1 && (b & 0x40))) {
			u8(x, b);
			return;
		}
		u8(x, b | 0x80);
	}
}

/* DWARF 2's .debug_info, .debug_abbrev and .debug_line for code in [lo, hi): one compile unit, no type or variable,
   whose line program has a sequence per function with rows (the functions' names are the symbol table's). A function's
   start takes its first row's line, so that a debugger stopping at the function's entry skips to the first row's
   code, past the prologue, as it does in a compiler's output. */
static void
putlines(Buf *info, Buf *abbrev, Buf *line, size_t n, uint8_t *const *code, const size_t *len, uintptr_t lo,
         uintptr_t hi, const QbemirGdbExtra *x)
{
	static const uint8_t std[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};   /* DW_LNS_copy .. DW_LNS_set_isa's operands */
	size_t at, hat;

	/* abbreviation 1: DW_TAG_compile_unit, no children: name (string), stmt_list (data4), low_pc, high_pc (addr) */
	static const uint8_t ab[] = {1, 0x11, 0, 0x03, 0x08, 0x10, 0x06, 0x11, 0x01, 0x12, 0x01, 0, 0, 0};
	put(abbrev, ab, sizeof ab);
	at = info->n;
	u32(info, 0);
	u16(info, 2);
	u32(info, 0);   /* the abbreviations' offset */
	u8(info, 8);
	uleb(info, 1);
	const char *cu = x->nfile ? x->files[0] : "qbemir";
	put(info, cu, strlen(cu) + 1);
	u32(info, 0);   /* the line program's offset */
	u64(info, lo);
	u64(info, hi);
	*(uint32_t *)(info->b + at) = (uint32_t)(info->n - at - 4);

	at = line->n;
	u32(line, 0);   /* unit_length */
	u16(line, 2);
	hat = line->n;
	u32(line, 0);   /* header_length */
	u8(line, 1);    /* minimum_instruction_length */
	u8(line, 1);    /* default_is_stmt */
	u8(line, (uint8_t)-5);   /* line_base */
	u8(line, 14);   /* line_range */
	u8(line, 13);   /* opcode_base */
	put(line, std, sizeof std);
	u8(line, 0);    /* no include directories */
	for (size_t f = 0; f < x->nfile; f++) {
		put(line, x->files[f], strlen(x->files[f]) + 1);
		uleb(line, 0);   /* directory, mtime, length */
		uleb(line, 0);
		uleb(line, 0);
	}
	u8(line, 0);
	*(uint32_t *)(line->b + hat) = (uint32_t)(line->n - hat - 4);
	for (size_t i = 0; i < n; i++) {
		uintptr_t a = (uintptr_t)code[i], b = a + len[i], pc = a;
		uint32_t file = 1, ln = 1;
		int any = 0;
		for (size_t r = 0; r < x->nline; r++) {
			const QbemirGdbLine *w = &x->lines[r];
			if (w->addr < a || w->addr >= b || w->file >= x->nfile)
				continue;
			if (!any) {   /* the sequence: DW_LNE_set_address, then a row at the function's start */
				u8(line, 0);
				uleb(line, 9);
				u8(line, 2);
				u64(line, a);
				any = 1;
				if (w->addr != a) {
					if (w->file + 1 != file)
						u8(line, 4), uleb(line, file = w->file + 1);   /* DW_LNS_set_file */
					if (w->line != ln)
						u8(line, 3), sleb(line, (int64_t)w->line - ln), ln = w->line;   /* DW_LNS_advance_line */
					u8(line, 1);   /* DW_LNS_copy */
				}
			}
			if (w->file + 1 != file)
				u8(line, 4), uleb(line, file = w->file + 1);
			if (w->line != ln)
				u8(line, 3), sleb(line, (int64_t)w->line - ln), ln = w->line;
			if (w->addr != pc)
				u8(line, 2), uleb(line, w->addr - pc), pc = w->addr;   /* DW_LNS_advance_pc */
			u8(line, 1);
		}
		if (!any)
			continue;
		if (b != pc)
			u8(line, 2), uleb(line, b - pc);
		u8(line, 0);   /* DW_LNE_end_sequence */
		uleb(line, 1);
		u8(line, 1);
	}
	*(uint32_t *)(line->b + at) = (uint32_t)(line->n - at - 4);
}

/* a function's entries from qbemir's unwind tables, for GDB. Those give the frame pointer's rules from the function's
   first byte, which holds at every call (all the C++ unwinder needs) but not in MIR's prologue: GDB stopped at a
   function's entry (a breakpoint by name) would take the caller's frame pointer for this one's and skip the caller.
   So when the code starts with MIR's prologue (qarch_prologue), the FDE's rules start after it, and the CIE's (the
   rule at a function's entry: CFA = rsp + 8 on x86-64) hold before. */
static void
putframe(Buf *ehf, const unsigned char *x, const uint8_t *code)
{
	uint32_t cie, flen, nl;
	size_t fde, ins, at, pro = qarch_prologue(code);

	memcpy(&cie, x, 4);
	fde = 4 + cie;
	if (!pro) {
		put(ehf, x, framelen(x));
		return;
	}
	memcpy(&flen, x + fde, 4);
	ins = fde + 4 + 4 + 16;   /* the augmentation data's length: 0 or 8, one byte of uleb128 */
	ins += 1 + x[ins];
	put(ehf, x, fde);
	at = ehf->n;
	put(ehf, x + fde, ins - fde);
	if (pro < 64)
		put(ehf, &(unsigned char){0x40 | (unsigned char)pro}, 1);   /* DW_CFA_advance_loc */
	else {
		put(ehf, "\x02", 1);   /* DW_CFA_advance_loc1 */
		put(ehf, &(unsigned char){(unsigned char)pro}, 1);
	}
	put(ehf, x + ins, fde + 4 + flen - ins);
	align(ehf, 8);   /* (zeros: DW_CFA_nop) */
	nl = (uint32_t)(ehf->n - at - 4);
	memcpy(ehf->b + at, &nl, 4);
}

void *
qbemir_gdb_add(size_t n, const char *const *name, uint8_t *const *code, const size_t *len,
               const unsigned char *const *frame)
{
	return qbemir_gdb_addx(n, name, code, len, frame, 0);
}

void *
qbemir_gdb_addx(size_t n, const char *const *name, uint8_t *const *code, const size_t *len,
                const unsigned char *const *frame, const QbemirGdbExtra *x)
{
	/* ET_REL, as LuaJIT's lj_gdbjit.c makes: GDB places each allocated section at its sh_addr, and a symbol's value is
	   an offset in its section. Sections: null, .text, .symtab, .strtab, .shstrtab, .eh_frame, and with line numbers
	   .debug_info, .debug_abbrev, .debug_line (putlines).
	   The .eh_frame is what GDB unwinds by: MIR's prologue (x86-64: mov %rbp,-8(%rsp); lea -8(%rsp),%rbp) is not one
	   GDB's prologue analysis knows, so without it a backtrace stops at the first frame of MIR's code. */
	static const char shstr[] = "\0.text\0.symtab\0.strtab\0.shstrtab\0.eh_frame\0.debug_info\0.debug_abbrev\0.debug_line";
	enum { TEXT = 1, SYMTAB, STRTAB, SHSTRTAB, EHFRAME, DINFO, DABBREV, DLINE, NSEC };
	size_t nsec = x && x->nline ? NSEC : DINFO;
	Buf o = {0}, str = {0}, ehf = {0};
	int hasleaf = 0;
	Elf64_Ehdr eh = {0};
	Elf64_Shdr sh[NSEC] = {{0}};
	Elf64_Sym sym = {0};
	uintptr_t lo = UINTPTR_MAX, hi = 0;
	size_t symoff;
	struct jit_code_entry *e;

	if (!n)
		return 0;
	for (size_t i = 0; i < n; i++) {
		if ((uintptr_t)code[i] < lo)
			lo = (uintptr_t)code[i];
		if ((uintptr_t)code[i] + len[i] > hi)
			hi = (uintptr_t)code[i] + len[i];
	}
	put(&o, 0, sizeof eh);
	put(&str, "", 1);
	/* the symbols: the null one, a file (local), then a global function per entry */
	align(&o, 8);
	symoff = o.n;
	put(&o, &sym, sizeof sym);
	sym.st_name = (Elf64_Word)put(&str, "qbemir", 7);
	sym.st_info = ELF64_ST_INFO(STB_LOCAL, STT_FILE);
	sym.st_shndx = SHN_ABS;
	put(&o, &sym, sizeof sym);
	for (size_t i = 0; i < n; i++) {
		const char *s = name[i] ? name[i] : "?";
		sym.st_name = (Elf64_Word)put(&str, s, strlen(s) + 1);
		sym.st_info = ELF64_ST_INFO(STB_GLOBAL, STT_FUNC);
		sym.st_other = STV_DEFAULT;
		sym.st_shndx = TEXT;
		sym.st_value = (uintptr_t)code[i] - lo;
		sym.st_size = len[i];
		put(&o, &sym, sizeof sym);
	}
	sh[TEXT] = (Elf64_Shdr){.sh_name = 1, .sh_type = SHT_NOBITS, .sh_flags = SHF_ALLOC | SHF_EXECINSTR,
	                        .sh_addr = lo, .sh_size = hi - lo, .sh_addralign = 16};
	sh[SYMTAB] = (Elf64_Shdr){.sh_name = 7, .sh_type = SHT_SYMTAB, .sh_offset = symoff, .sh_size = o.n - symoff,
	                          .sh_link = STRTAB, .sh_info = 2, .sh_addralign = 8, .sh_entsize = sizeof sym};
	sh[STRTAB] = (Elf64_Shdr){.sh_name = 15, .sh_type = SHT_STRTAB, .sh_offset = o.n, .sh_size = str.n, .sh_addralign = 1};
	put(&o, str.b, str.n);
	sh[SHSTRTAB] = (Elf64_Shdr){.sh_name = 23, .sh_type = SHT_STRTAB, .sh_offset = o.n, .sh_size = sizeof shstr,
	                            .sh_addralign = 1};
	put(&o, shstr, sizeof shstr);
	/* .eh_frame: a loaded object's own section first, at its address (its pointers are pc-relative); each function's
	   entries as qbemir registered them (their addresses are absolute, so the section's own place does not matter),
	   and for a function without, an FDE of a CIE that describes a leaf (qarch_leafcie: on x86-64, CFA = rsp + 8 all
	   along) */
	if (x && x->nehf)
		put(&ehf, x->ehf, x->nehf);
	for (size_t i = 0; i < n; i++)
		if (frame && frame[i])
			putframe(&ehf, frame[i], code[i]);
		else if (frame)
			hasleaf = 1;
	if (hasleaf) {
		size_t leafcie = ehf.n;
		u32(&ehf, 4 + qarch_leafcielen);
		u32(&ehf, 0);
		put(&ehf, qarch_leafcie, qarch_leafcielen);
		for (size_t i = 0; i < n; i++) {
			if (frame && frame[i])
				continue;
			u32(&ehf, 4 + 8 + 8 + 8);
			u32(&ehf, (uint32_t)(ehf.n - leafcie));   /* the CIE, back from this field */
			u64(&ehf, (uintptr_t)code[i]);
			u64(&ehf, len[i]);
			u64(&ehf, 0);   /* no augmentation data, then padding */
		}
	}
	u32(&ehf, 0);
	align(&o, 8);
	sh[EHFRAME] = (Elf64_Shdr){.sh_name = 33, .sh_type = SHT_PROGBITS, .sh_flags = SHF_ALLOC, .sh_offset = o.n,
	                           .sh_size = ehf.n, .sh_addralign = 8};
	put(&o, ehf.b, ehf.n);
	free(ehf.b);
	if (nsec > DINFO) {
		Buf info = {0}, abbrev = {0}, line = {0};
		putlines(&info, &abbrev, &line, n, code, len, lo, hi, x);
		sh[DINFO] = (Elf64_Shdr){.sh_name = 43, .sh_type = SHT_PROGBITS, .sh_offset = o.n, .sh_size = info.n,
		                         .sh_addralign = 1};
		put(&o, info.b, info.n);
		sh[DABBREV] = (Elf64_Shdr){.sh_name = 55, .sh_type = SHT_PROGBITS, .sh_offset = o.n, .sh_size = abbrev.n,
		                           .sh_addralign = 1};
		put(&o, abbrev.b, abbrev.n);
		sh[DLINE] = (Elf64_Shdr){.sh_name = 69, .sh_type = SHT_PROGBITS, .sh_offset = o.n, .sh_size = line.n,
		                         .sh_addralign = 1};
		put(&o, line.b, line.n);
		free(info.b);
		free(abbrev.b);
		free(line.b);
	}
	align(&o, 8);
	memcpy(eh.e_ident, ELFMAG, SELFMAG);
	eh.e_ident[EI_CLASS] = ELFCLASS64;
	eh.e_ident[EI_DATA] = ELFDATA2LSB;
	eh.e_ident[EI_VERSION] = EV_CURRENT;
	eh.e_type = ET_REL;
	eh.e_machine = qarch_elf_machine;
	eh.e_version = EV_CURRENT;
	eh.e_ehsize = sizeof eh;
	eh.e_shentsize = sizeof sh[0];
	eh.e_shnum = (Elf64_Half)nsec;
	eh.e_shstrndx = SHSTRTAB;
	eh.e_shoff = put(&o, sh, nsec * sizeof sh[0]);
	memcpy(o.b, &eh, sizeof eh);
	free(str.b);
	/* GDB places .eh_frame at its sh_addr too: the object's own copy, an address no code has, or the loaded section's */
	((Elf64_Shdr *)(o.b + eh.e_shoff))[EHFRAME].sh_addr = x && x->nehf ? (uintptr_t)x->ehf
	                                                                   : (uintptr_t)o.b + sh[EHFRAME].sh_offset;

	e = calloc(1, sizeof *e);
	if (!e) {
		free(o.b);
		return 0;
	}
	e->symfile_addr = (const char *)o.b;
	e->symfile_size = o.n;
	pthread_mutex_lock(&jitlock);
	e->next_entry = __jit_debug_descriptor.first_entry;
	if (e->next_entry)
		e->next_entry->prev_entry = e;
	__jit_debug_descriptor.first_entry = e;
	__jit_debug_descriptor.relevant_entry = e;
	__jit_debug_descriptor.action_flag = 1;
	__jit_debug_register_code();
	__jit_debug_descriptor.action_flag = 0;
	pthread_mutex_unlock(&jitlock);
	return e;
}

void
qbemir_gdb_remove(void *p)
{
	struct jit_code_entry *e = p;
	if (!e)
		return;
	pthread_mutex_lock(&jitlock);
	if (e->prev_entry)
		e->prev_entry->next_entry = e->next_entry;
	else
		__jit_debug_descriptor.first_entry = e->next_entry;
	if (e->next_entry)
		e->next_entry->prev_entry = e->prev_entry;
	__jit_debug_descriptor.relevant_entry = e;
	__jit_debug_descriptor.action_flag = 2;
	__jit_debug_register_code();
	__jit_debug_descriptor.action_flag = 0;
	pthread_mutex_unlock(&jitlock);
	free((void *)e->symfile_addr);
	free(e);
}

/* ---- assembly text loaded in process ----
   The object is laid out in one mapping: the sections that are not written (code, read-only data) and after them a
   stub per far call and a GOT slot per GOT reference; then, from the next page, the writable sections. The first part
   is made read and execute once the relocations are applied. */

struct AsmObj {
	unsigned char *mem;
	size_t len;
	Elf64_Sym *sym;
	size_t nsym;
	char *str;
	uintptr_t *addr;   /* each symbol's address */
	/* the sections whose names are C identifiers, for __start_NAME and __stop_NAME, which a linker defines (asm goto's
	   jump table: the template adds to a section, the C code walks it) */
	struct ASec { char *name; uintptr_t lo, hi; } *sec;
	size_t nsec;
	void *gdb;
	unsigned char *ehf;   /* its .eh_frame, registered with the unwinder (__register_frame) */
};

extern void __register_frame(void *);
extern void __deregister_frame(void *);

static void
seterr(char *err, size_t nerr, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, nerr, fmt, ap);
	va_end(ap);
}

static unsigned char *
readall(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	unsigned char *b = 0;
	long sz = 0;

	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) == 0 && (sz = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 && (b = malloc(sz))
	    && fread(b, 1, sz, f) != (size_t)sz) {
		free(b);
		b = 0;
	}
	if (b)
		*n = (size_t)sz;
	fclose(f);
	return b;
}

/* The text's object from tools/qbe-as, in process, or 0: the caller runs cc. QBEMIR_AS=gas turns it off. The library is
   its own shared object, loaded when there is asm to assemble, so that hosts link no C++ (QBEMIR_AS_LIB: where
   scripts/setup-qbe-mir.sh put it; not on a target it does not assemble for). */
#ifdef QBEMIR_AS_LIB
#include "../qbe-as/libqbe-as.h"

static QbeAsObject ownas;

static void
ownas_open(void)
{
	const char *as = getenv("QBEMIR_AS");
	void *h;

	if (as && strcmp(as, "gas") == 0)
		return;
	if ((h = dlopen(QBEMIR_AS_LIB, RTLD_NOW | RTLD_LOCAL)))
		ownas = (QbeAsObject)dlsym(h, "qbe_as_object");
}

static unsigned char *
own_assemble(const char *text, size_t len, size_t *n)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	const char *dbg = getenv("QBEMIR_AS_DEBUG");
	char why[512] = "libqbe-as.so is not loaded";
	unsigned char *b;

	pthread_once(&once, ownas_open);
	b = ownas ? ownas(text, len, "inline asm", n, why, sizeof why) : 0;
	if (dbg && *dbg == '1')
		fprintf(stderr, "qbemir: inline asm: %s%s\n", b ? "qbe-as" : "cc: ", b ? "" : why);
	return b;
}
#else
static unsigned char *own_assemble(const char *text, size_t len, size_t *n) { (void)text, (void)len, (void)n; return 0; }
#endif

/* the text's object: the cache's, qbe-as's (made as fast as a file is read, so not kept), or cc -c's; or 0 with the
   assembler's first message in err */
static unsigned char *
assemble(const char *text, size_t len, const char *cachedir, uint64_t h, size_t *n, char *err, size_t nerr)
{
	char src[4096], obj[4096], keep[4096], msg[512];
	const char *dir = cachedir;
	unsigned char *b;
	int fd, pfd[2], st;
	ssize_t got = 0, r;
	pid_t pid;

	if (cachedir) {
		snprintf(keep, sizeof keep, "%s/asm-%016llx.o", cachedir, (unsigned long long)h);
		if ((b = readall(keep, n)))
			return b;
	}
	if ((b = own_assemble(text, len, n)))
		return b;
	if (!dir && !(dir = getenv("TMPDIR")))
		dir = "/tmp";
	snprintf(src, sizeof src, "%s/qbemir-asm-XXXXXX.s", dir);
	if ((fd = mkstemps(src, 2)) < 0) {
		seterr(err, nerr, "inline asm: cannot make a file in %s: %s", dir, strerror(errno));
		return 0;
	}
	if (write(fd, text, len) != (ssize_t)len || write(fd, "\n", 1) != 1) {
		close(fd);
		unlink(src);
		seterr(err, nerr, "inline asm: cannot write %s", src);
		return 0;
	}
	close(fd);
	snprintf(obj, sizeof obj, "%.*s.o", (int)strlen(src) - 2, src);
	if (pipe(pfd) != 0 || (pid = fork()) < 0) {
		unlink(src);
		seterr(err, nerr, "inline asm: cannot run the assembler");
		return 0;
	}
	if (pid == 0) {
		dup2(pfd[1], 1);
		dup2(pfd[1], 2);
		close(pfd[0]);
		close(pfd[1]);
		/* $CC may be several words (ccache cc) */
		char cmd[256];
		snprintf(cmd, sizeof cmd, "exec ${CC:-cc} %s -c -x assembler -o \"$1\" \"$2\"", qarch_asm_cc);
		execl("/bin/sh", "sh", "-c", cmd, "sh", obj, src, (char *)0);
		_exit(127);
	}
	close(pfd[1]);
	while (got < (ssize_t)sizeof msg - 1 && (r = read(pfd[0], msg + got, sizeof msg - 1 - got)) > 0)
		got += r;
	msg[got] = 0;
	while (read(pfd[0], keep, sizeof keep) > 0)
		;
	close(pfd[0]);
	waitpid(pid, &st, 0);
	unlink(src);
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || !(b = readall(obj, n))) {
		unlink(obj);
		if (got && msg[got - 1] == '\n')
			msg[got - 1] = 0;
		seterr(err, nerr, "inline asm: the assembler failed: %s", *msg ? msg : "(no message)");
		return 0;
	}
	if (cachedir) {   /* kept for the next run: the same text makes the same object */
		snprintf(keep, sizeof keep, "%s/asm-%016llx.o", cachedir, (unsigned long long)h);
		if (rename(obj, keep) != 0)
			unlink(obj);
	} else
		unlink(obj);
	return b;
}

static int fits32(int64_t v) { return v == (int32_t)v; }

AsmObj *
asmobj_load(const char *text, size_t len, const char *cachedir, void *(*look)(void *, const char *), void *arg,
            int gdb, char *err, size_t nerr)
{
	uint64_t h = 0xcbf29ce484222325ull;
	size_t n = 0, ro = 0, rw = 0, nstub = 0, ngot = 0, pg = (size_t)sysconf(_SC_PAGESIZE);
	unsigned char *f;
	Elf64_Ehdr *eh;
	Elf64_Shdr *sh, *symsh = 0;
	size_t *at = 0;   /* each section's offset in the mapping, or (size_t)-1: not loaded */
	AsmObj *o = 0;
	AsmRel c = {0};
	int ok = 0;
	size_t ehx = 0;   /* the .eh_frame section, if any */

	for (size_t i = 0; i < len; i++)
		h = (h ^ (unsigned char)text[i]) * 0x100000001b3ull;
	if (!(f = assemble(text, len, cachedir, h, &n, err, nerr)))
		return 0;
	eh = (Elf64_Ehdr *)f;
	if (n < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64
	    || eh->e_type != ET_REL || eh->e_machine != qarch_elf_machine
	    || eh->e_shoff + (size_t)eh->e_shnum * sizeof *sh > n) {
		seterr(err, nerr, "inline asm: the assembler's object is not an %s ELF relocatable", qarch_elf_name);
		goto out;
	}
	sh = (Elf64_Shdr *)(f + eh->e_shoff);
	at = calloc(eh->e_shnum, sizeof *at);
	o = calloc(1, sizeof *o);
	if (!at || !o)
		goto out;
	/* the layout: the sections not written (pass 0), then the written ones (pass 1) */
	for (size_t i = 0; i < eh->e_shnum; i++) {
		at[i] = (size_t)-1;
		if (sh[i].sh_type == SHT_SYMTAB)
			symsh = &sh[i];
		if (sh[i].sh_type == SHT_RELA)
			for (size_t r = 0; r < sh[i].sh_size / sizeof(Elf64_Rela); r++)
				qarch_asm_count((unsigned)ELF64_R_TYPE(((Elf64_Rela *)(f + sh[i].sh_offset))[r].r_info), &nstub, &ngot);
	}
	for (int pass = 0; pass < 2; pass++)
		for (size_t i = 0; i < eh->e_shnum; i++) {
			Elf64_Shdr *s = &sh[i];
			size_t a = s->sh_addralign ? s->sh_addralign : 1, *end = pass ? &rw : &ro;
			const char *snm = (char *)f + sh[eh->e_shstrndx].sh_offset + s->sh_name;
			if (!(s->sh_flags & SHF_ALLOC) || s->sh_type == SHT_NOTE)
				continue;
			/* .eh_frame (x86-64's SHT_X86_64_UNWIND; gas's .cfi_* directives make it): loaded and relocated with the
			   code, followed by the zero word that ends it for __register_frame (a linker's crtend.o adds one) */
			if ((qarch_elf_machine == EM_X86_64 && s->sh_type == SHT_X86_64_UNWIND)
			    || (s->sh_type == SHT_PROGBITS && strcmp(snm, ".eh_frame") == 0)) {
				if (pass || !s->sh_size)
					continue;
				ro = (ro + 7) / 8 * 8;
				at[i] = ro;
				ro += s->sh_size + 4;
				ehx = i;
				continue;
			}
			if (s->sh_type == SHT_INIT_ARRAY || s->sh_type == SHT_FINI_ARRAY || s->sh_type == SHT_PREINIT_ARRAY
			    || (s->sh_flags & SHF_TLS)) {
				seterr(err, nerr, "inline asm: section %s is not supported",
				       (char *)f + sh[eh->e_shstrndx].sh_offset + s->sh_name);
				goto out;
			}
			if ((s->sh_type != SHT_PROGBITS && s->sh_type != SHT_NOBITS) || !!(s->sh_flags & SHF_WRITE) != pass)
				continue;
			*end = (*end + a - 1) / a * a;
			at[i] = *end;
			*end += s->sh_size;
		}
	if (!symsh) {
		seterr(err, nerr, "inline asm: the assembler's object has no symbol table");
		goto out;
	}
	/* the symbol table outlives the file's bytes */
	o->nsym = symsh->sh_size / sizeof *o->sym;
	o->sym = malloc(o->nsym * sizeof *o->sym + 1);
	o->str = malloc(sh[symsh->sh_link].sh_size + 1);
	o->addr = calloc(o->nsym + 1, sizeof *o->addr);
	if (!o->sym || !o->str || !o->addr)
		goto out;
	memcpy(o->sym, f + symsh->sh_offset, o->nsym * sizeof *o->sym);
	memcpy(o->str, f + sh[symsh->sh_link].sh_offset, sh[symsh->sh_link].sh_size);
	o->str[sh[symsh->sh_link].sh_size] = 0;
	size_t stubs = (ro + 15) / 16 * 16, got = stubs + nstub * qarch_asm_stubsize, rwat = (got + ngot * 8 + pg - 1) / pg * pg;
	o->len = rwat + (rw + pg - 1) / pg * pg;
	if (!o->len)
		o->len = pg;
	for (size_t i = 0; i < eh->e_shnum; i++)
		if (at[i] != (size_t)-1 && (sh[i].sh_flags & SHF_WRITE))
			at[i] += rwat;
	/* the symbols the text does not define: qbemir's resolver (the IL's definitions), then the process */
	for (size_t i = 1; i < o->nsym; i++) {
		Elf64_Sym *y = &o->sym[i];
		const char *nm = o->str + y->st_name;
		void *p;
		if (y->st_shndx == SHN_UNDEF) {
			if (!(p = look(arg, nm)) && !(p = dlsym(RTLD_DEFAULT, nm)) && ELF64_ST_BIND(y->st_info) != STB_WEAK) {
				seterr(err, nerr, "inline asm: undefined symbol %s", nm);
				goto out;
			}
			o->addr[i] = (uintptr_t)p;
		} else if (y->st_shndx == SHN_COMMON) {
			seterr(err, nerr, "inline asm: common symbol %s is not supported", nm);
			goto out;
		}
	}
	/* the mapping: near the data the code reaches by a 32-bit displacement, if any (a call's target may be anywhere:
	   a far one goes through a stub) */
	uintptr_t near = 0;
	for (size_t i = 0; i < eh->e_shnum && !near; i++)
		if (sh[i].sh_type == SHT_RELA && sh[i].sh_info < eh->e_shnum && at[sh[i].sh_info] != (size_t)-1)
			for (size_t r = 0; r < sh[i].sh_size / sizeof(Elf64_Rela) && !near; r++) {
				Elf64_Rela *x = (Elf64_Rela *)(f + sh[i].sh_offset) + r;
				size_t s = ELF64_R_SYM(x->r_info);
				if (qarch_asm_near((unsigned)ELF64_R_TYPE(x->r_info)) && s < o->nsym && o->sym[s].st_shndx == SHN_UNDEF
				    && ELF64_ST_TYPE(o->sym[s].st_info) != STT_FUNC)
					near = o->addr[s];
			}
	o->mem = MAP_FAILED;
	for (int t = 0; near && t < 2 && o->mem == MAP_FAILED; t++) {
		uintptr_t hint = (near & ~(uintptr_t)(pg - 1)) + (t ? -((uintptr_t)1 << 30) : (uintptr_t)1 << 30);
		o->mem = mmap((void *)hint, o->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (o->mem != MAP_FAILED && !fits32((int64_t)((uintptr_t)o->mem - near))) {
			munmap(o->mem, o->len);
			o->mem = MAP_FAILED;
		}
	}
	if (o->mem == MAP_FAILED)
		o->mem = mmap(0, o->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (o->mem == MAP_FAILED) {
		o->mem = 0;
		seterr(err, nerr, "inline asm: no memory for the code");
		goto out;
	}
	for (size_t i = 0; i < eh->e_shnum; i++)
		if (at[i] != (size_t)-1 && (sh[i].sh_type == SHT_PROGBITS || sh[i].sh_type == SHT_X86_64_UNWIND))
			memcpy(o->mem + at[i], f + sh[i].sh_offset, sh[i].sh_size);
	for (size_t i = 1; i < o->nsym; i++) {
		Elf64_Sym *y = &o->sym[i];
		if (y->st_shndx == SHN_ABS)
			o->addr[i] = y->st_value;
		else if (y->st_shndx != SHN_UNDEF && y->st_shndx < eh->e_shnum && at[y->st_shndx] != (size_t)-1)
			o->addr[i] = (uintptr_t)o->mem + at[y->st_shndx] + y->st_value;
	}
	/* the relocations of the sections loaded (qarch_asm_reloc) */
	c.mem = o->mem;
	c.stubs = stubs;
	c.got = got;
	c.addr = o->addr;
	c.nsym = o->nsym;
	c.err = err;
	c.nerr = nerr;
	for (size_t i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_RELA || sh[i].sh_info >= eh->e_shnum || at[sh[i].sh_info] == (size_t)-1)
			continue;
		c.base = o->mem + at[sh[i].sh_info];
		c.rel = (Elf64_Rela *)(f + sh[i].sh_offset);
		c.nrel = sh[i].sh_size / sizeof(Elf64_Rela);
		free(c.val);
		free(c.has);
		c.val = calloc(c.nrel + 1, sizeof *c.val);
		c.has = calloc(c.nrel + 1, 1);
		if (!c.val || !c.has)
			goto out;
		for (size_t r = 0; r < c.nrel; r++) {
			Elf64_Rela *x = &c.rel[r];
			size_t s = ELF64_R_SYM(x->r_info);
			unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
			if (s >= o->nsym || x->r_offset + qarch_asm_relsize(t) > sh[sh[i].sh_info].sh_size) {
				seterr(err, nerr, "inline asm: a bad relocation");
				goto out;
			}
			const char *nm = o->str + o->sym[s].st_name;
			Elf64_Half sx = o->sym[s].st_shndx;
			if (s && sx != SHN_UNDEF && sx != SHN_ABS && (sx >= eh->e_shnum || at[sx] == (size_t)-1)) {
				seterr(err, nerr, "inline asm: a reference to a section not loaded (%s) is not supported",
				       (char *)f + sh[eh->e_shstrndx].sh_offset + (sx < eh->e_shnum ? sh[sx].sh_name : 0));
				goto out;
			}
			if (qarch_asm_reloc(&c, r, (int64_t)o->addr[s], nm, ELF64_ST_TYPE(o->sym[s].st_info) == STT_FUNC) != 0)
				goto out;
		}
	}
	for (size_t i = 0; i < eh->e_shnum; i++) {
		const char *nm = (char *)f + sh[eh->e_shstrndx].sh_offset + sh[i].sh_name;
		if (at[i] == (size_t)-1 || !*nm || strspn(nm, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")
		    != strlen(nm))
			continue;
		struct ASec *a = realloc(o->sec, (o->nsec + 1) * sizeof *o->sec);
		if (!a)
			goto out;
		o->sec = a;
		o->sec[o->nsec++] = (struct ASec){strdup(nm), (uintptr_t)o->mem + at[i], (uintptr_t)o->mem + at[i] + sh[i].sh_size};
	}
	if (rwat && mprotect(o->mem, rwat, PROT_READ | PROT_EXEC) != 0) {
		seterr(err, nerr, "inline asm: cannot make the code executable");
		goto out;
	}
	if (ehx) {   /* (the zero word after it: the mapping's own zeros) */
		o->ehf = o->mem + at[ehx];
		__register_frame(o->ehf);
	}
	if (gdb) {   /* the helpers' names; their prologue (x86-64: push %rbp; mov %rsp,%rbp) is one GDB analyses itself */
		const char **nm = calloc(o->nsym + 1, sizeof *nm);
		uint8_t **code = calloc(o->nsym + 1, sizeof *code);
		size_t *ln = calloc(o->nsym + 1, sizeof *ln), k = 0;
		for (size_t i = 1; i < o->nsym && nm && code && ln; i++)
			if (ELF64_ST_TYPE(o->sym[i].st_info) == STT_FUNC && o->sym[i].st_shndx != SHN_UNDEF && o->addr[i]
			    && o->sym[i].st_size) {
				nm[k] = o->str + o->sym[i].st_name;
				code[k] = (uint8_t *)o->addr[i];
				ln[k++] = o->sym[i].st_size;
			}
		/* with the .eh_frame, as it is loaded: GDB unwinds a helper by it, not by analysing its prologue */
		QbemirGdbExtra ex = {.ehf = o->ehf, .nehf = ehx ? sh[ehx].sh_size : 0};
		if (k)
			o->gdb = qbemir_gdb_addx(k, nm, code, ln, 0, &ex);
		free(nm);
		free(code);
		free(ln);
	}
	ok = 1;
out:
	free(c.val);
	free(c.has);
	free(f);
	free(at);
	if (!ok) {
		asmobj_free(o);
		o = 0;
	}
	return o;
}

void *
asmobj_sym(AsmObj *o, const char *name)
{
	for (size_t i = 1; i < o->nsym; i++)
		if (o->sym[i].st_shndx != SHN_UNDEF && ELF64_ST_TYPE(o->sym[i].st_info) != STT_SECTION
		    && ELF64_ST_TYPE(o->sym[i].st_info) != STT_FILE && strcmp(o->str + o->sym[i].st_name, name) == 0)
			return (void *)o->addr[i];
	for (size_t i = 0; i < o->nsec; i++) {
		if (strncmp(name, "__start_", 8) == 0 && strcmp(name + 8, o->sec[i].name) == 0)
			return (void *)o->sec[i].lo;
		if (strncmp(name, "__stop_", 7) == 0 && strcmp(name + 7, o->sec[i].name) == 0)
			return (void *)o->sec[i].hi;
	}
	return 0;
}

void
asmobj_free(AsmObj *o)
{
	if (!o)
		return;
	qbemir_gdb_remove(o->gdb);
	if (o->ehf)
		__deregister_frame(o->ehf);
	if (o->mem)
		munmap(o->mem, o->len);
	for (size_t i = 0; i < o->nsec; i++)
		free(o->sec[i].name);
	free(o->sec);
	free(o->sym);
	free(o->str);
	free(o->addr);
	free(o);
}
