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

static int fits32(int64_t v) { return v == (int32_t)v; }

/* where the relocations of an object put their stubs (16 bytes each) and GOT slots (8; got0 is the first) */
typedef struct { unsigned char *stub, *got0, *got; } QeArea;

/* the target's part (docs/notes/qbe-mir.md, "Targets"): the ELF machine, MIR's prologue and a leaf's CIE for GDB, and
   the assembler's relocations. Each defines:
     QE_EM, QE_NAME                 the ELF machine and its name for messages
     qe_leafcie[]                   a CIE (from its version byte) whose rules hold all along in a function without a
                                    frame: the return address where a call left it
     qe_prologue(code)              the length of MIR's prologue at code (0 if it is not one): the FDE's rules are
                                    moved after it for GDB
     qe_relsize(type)               the bytes a relocation type writes (0: not supported)
     qe_relcount(type, &stub, &got) how many stubs (16 bytes) and GOT slots (8) a relocation may need
     qe_neardata(type, func)        whether the relocation reaches its symbol by a displacement the mapping must be
                                    near (data only: calls go through a stub)
     qe_nearok(d)                   whether a displacement d from the mapping is within that reach
     qe_reloc(type, p, S, A, func, area)   the relocation applied at p (its stubs and GOT slots taken from area): 0,
                                    or a message with one %s (the symbol's name) */
#if defined(__x86_64__)
#include "qbemir-elf-x86_64.c"
#elif defined(__aarch64__)
#include "qbemir-elf-aarch64.c"
#else
#error "qbemir: no target part for this machine (tools/qbe-mir/qbemir-elf-ARCH.c)"
#endif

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

/* a function's entries from qbemir's unwind tables, for GDB. Those give the frame pointer's rules from the function's
   first byte, which holds at every call (all the C++ unwinder needs) but not in MIR's prologue: GDB stopped at a
   function's entry (a breakpoint by name) would take the caller's frame pointer for this one's and skip the caller.
   So when the code starts with MIR's prologue, the FDE's rules start after it, and the CIE's (the return address
   where the call left it) hold before. */
static void
putframe(Buf *ehf, const unsigned char *x, const uint8_t *code)
{
	uint32_t cie, flen, nl;
	size_t fde, ins, at, plen = qe_prologue(code);

	memcpy(&cie, x, 4);
	fde = 4 + cie;
	if (!plen) {
		put(ehf, x, framelen(x));
		return;
	}
	memcpy(&flen, x + fde, 4);
	ins = fde + 4 + 4 + 16;   /* the augmentation data's length: 0 or 8, one byte of uleb128 */
	ins += 1 + x[ins];
	put(ehf, x, fde);
	at = ehf->n;
	put(ehf, x + fde, ins - fde);
	if (plen < 64) {   /* DW_CFA_advance_loc (qbemir's code alignment factor is 1) */
		unsigned char a = (unsigned char)(0x40 | plen);
		put(ehf, &a, 1);
	} else {   /* DW_CFA_advance_loc1 */
		unsigned char a[2] = {0x02, (unsigned char)plen};
		put(ehf, a, 2);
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
	/* ET_REL, as LuaJIT's lj_gdbjit.c makes: GDB places each allocated section at its sh_addr, and a symbol's value is
	   an offset in its section. Sections: null, .text, .symtab, .strtab, .shstrtab, .eh_frame.
	   The .eh_frame is what GDB unwinds by: MIR's prologue (x86-64: mov %rbp,-8(%rsp); lea -8(%rsp),%rbp) is not one
	   GDB's prologue analysis knows, so without it a backtrace stops at the first frame of MIR's code. */
	static const char shstr[] = "\0.text\0.symtab\0.strtab\0.shstrtab\0.eh_frame";
	enum { TEXT = 1, SYMTAB, STRTAB, SHSTRTAB, EHFRAME, NSEC };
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
	/* .eh_frame: each function's entries as qbemir registered them (their addresses are absolute, so the section's own
	   place does not matter), and for a function without, an FDE of a CIE whose rules hold all along (qe_leafcie) */
	for (size_t i = 0; i < n; i++)
		if (frame && frame[i])
			putframe(&ehf, frame[i], code[i]);
		else if (frame)
			hasleaf = 1;
	if (hasleaf) {
		const unsigned char *cie = qe_leafcie;
		size_t leafcie = ehf.n;
		u32(&ehf, 4 + sizeof qe_leafcie);
		u32(&ehf, 0);
		put(&ehf, cie, sizeof qe_leafcie);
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
	align(&o, 8);
	memcpy(eh.e_ident, ELFMAG, SELFMAG);
	eh.e_ident[EI_CLASS] = ELFCLASS64;
	eh.e_ident[EI_DATA] = ELFDATA2LSB;
	eh.e_ident[EI_VERSION] = EV_CURRENT;
	eh.e_type = ET_REL;
	eh.e_machine = QE_EM;
	eh.e_version = EV_CURRENT;
	eh.e_ehsize = sizeof eh;
	eh.e_shentsize = sizeof sh[0];
	eh.e_shnum = NSEC;
	eh.e_shstrndx = SHSTRTAB;
	eh.e_shoff = put(&o, sh, sizeof sh);
	memcpy(o.b, &eh, sizeof eh);
	free(str.b);
	/* GDB places .eh_frame at its sh_addr too: the object's own copy, an address no code has */
	((Elf64_Shdr *)(o.b + eh.e_shoff))[EHFRAME].sh_addr = (uintptr_t)o.b + sh[EHFRAME].sh_offset;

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
};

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

/* cc -c of the text: the object's bytes, or 0 with the assembler's first message in err */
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
		execl("/bin/sh", "sh", "-c", "exec ${CC:-cc} -c -x assembler -o \"$1\" \"$2\"", "sh", obj, src, (char *)0);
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
	int ok = 0;

	for (size_t i = 0; i < len; i++)
		h = (h ^ (unsigned char)text[i]) * 0x100000001b3ull;
	if (!(f = assemble(text, len, cachedir, h, &n, err, nerr)))
		return 0;
	eh = (Elf64_Ehdr *)f;
	if (n < sizeof *eh || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64
	    || eh->e_type != ET_REL || eh->e_machine != QE_EM || eh->e_shoff + (size_t)eh->e_shnum * sizeof *sh > n) {
		seterr(err, nerr, "inline asm: the assembler's object is not an %s ELF relocatable", QE_NAME);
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
				qe_relcount((unsigned)ELF64_R_TYPE(((Elf64_Rela *)(f + sh[i].sh_offset))[r].r_info), &nstub, &ngot);
	}
	for (int pass = 0; pass < 2; pass++)
		for (size_t i = 0; i < eh->e_shnum; i++) {
			Elf64_Shdr *s = &sh[i];
			size_t a = s->sh_addralign ? s->sh_addralign : 1, *end = pass ? &rw : &ro;
			/* .eh_frame (x86-64's SHT_X86_64_UNWIND) and notes are not needed to run the code */
			if (!(s->sh_flags & SHF_ALLOC) || s->sh_type == SHT_NOTE || s->sh_type == SHT_X86_64_UNWIND
			    || strcmp((char *)f + sh[eh->e_shstrndx].sh_offset + s->sh_name, ".eh_frame") == 0)
				continue;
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
	size_t stubs = (ro + 15) / 16 * 16, got = stubs + nstub * 16, rwat = (got + ngot * 8 + pg - 1) / pg * pg;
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
	/* the mapping: near the data the code reaches by a displacement (x86-64: 32 bits, aarch64: adrp's 4 GB), if any (a
	   call's target may be anywhere: a far one goes through a stub) */
	uintptr_t near = 0;
	for (size_t i = 0; i < eh->e_shnum && !near; i++)
		if (sh[i].sh_type == SHT_RELA && sh[i].sh_info < eh->e_shnum && at[sh[i].sh_info] != (size_t)-1)
			for (size_t r = 0; r < sh[i].sh_size / sizeof(Elf64_Rela) && !near; r++) {
				Elf64_Rela *x = (Elf64_Rela *)(f + sh[i].sh_offset) + r;
				size_t s = ELF64_R_SYM(x->r_info);
				if (s < o->nsym && o->sym[s].st_shndx == SHN_UNDEF
				    && qe_neardata((unsigned)ELF64_R_TYPE(x->r_info), ELF64_ST_TYPE(o->sym[s].st_info) == STT_FUNC))
					near = o->addr[s];
			}
	o->mem = MAP_FAILED;
	for (int t = 0; near && t < 2 && o->mem == MAP_FAILED; t++) {
		uintptr_t hint = (near & ~(uintptr_t)(pg - 1)) + (t ? -((uintptr_t)1 << 30) : (uintptr_t)1 << 30);
		o->mem = mmap((void *)hint, o->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (o->mem != MAP_FAILED && (!qe_nearok((int64_t)((uintptr_t)o->mem - near))
		                             || !qe_nearok((int64_t)((uintptr_t)o->mem + o->len - near)))) {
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
		if (at[i] != (size_t)-1 && sh[i].sh_type == SHT_PROGBITS)
			memcpy(o->mem + at[i], f + sh[i].sh_offset, sh[i].sh_size);
	for (size_t i = 1; i < o->nsym; i++) {
		Elf64_Sym *y = &o->sym[i];
		if (y->st_shndx == SHN_ABS)
			o->addr[i] = y->st_value;
		else if (y->st_shndx != SHN_UNDEF && y->st_shndx < eh->e_shnum && at[y->st_shndx] != (size_t)-1)
			o->addr[i] = (uintptr_t)o->mem + at[y->st_shndx] + y->st_value;
	}
	/* the relocations of the sections loaded */
	QeArea ar = {o->mem + stubs, o->mem + got, o->mem + got};
	for (size_t i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_RELA || sh[i].sh_info >= eh->e_shnum || at[sh[i].sh_info] == (size_t)-1)
			continue;
		unsigned char *base = o->mem + at[sh[i].sh_info];
		for (size_t r = 0; r < sh[i].sh_size / sizeof(Elf64_Rela); r++) {
			Elf64_Rela *x = (Elf64_Rela *)(f + sh[i].sh_offset) + r;
			size_t s = ELF64_R_SYM(x->r_info);
			unsigned t = (unsigned)ELF64_R_TYPE(x->r_info);
			unsigned char *p = base + x->r_offset;
			if (s >= o->nsym || !qe_relsize(t) || x->r_offset + qe_relsize(t) > sh[sh[i].sh_info].sh_size) {
				if (s < o->nsym && !qe_relsize(t))
					seterr(err, nerr, "inline asm: relocation type %u (of %s) is not supported", t,
					       o->str + o->sym[s].st_name);
				else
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
			const char *msg = qe_reloc(t, p, (int64_t)o->addr[s], x->r_addend,
			                           ELF64_ST_TYPE(o->sym[s].st_info) == STT_FUNC, &ar);
			if (msg) {
				seterr(err, nerr, msg, nm);
				goto out;
			}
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
	if (rwat)
		__builtin___clear_cache((char *)o->mem, (char *)o->mem + rwat);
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
		if (k)
			o->gdb = qbemir_gdb_add(k, nm, code, ln, 0);
		free(nm);
		free(code);
		free(ln);
	}
	ok = 1;
out:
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
