/* qbemir's object pieces on macOS (Apple silicon), in place of qbemir-elf.c: the Mach-O object of a unit's assembly text
   (qbemir-asm.c) loaded in process. The names in it have Mach-O's leading underscore; the interface's have not
   (qbemir-elf.h). GDB's JIT interface is not there: nothing is registered with a debugger. */
#include <dlfcn.h>
#include <mach-o/arm64/reloc.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach-o/reloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/rbtree.h>
#include <unistd.h>

#include "qbemir-elf.h"
#include "qbemir-os.h"

/* ---- unwind tables ----
   Apple's unwinder has two ways to know code that no image holds. __register_frame takes one FDE, but such a frame has no
   Mach-O header, and macOS 15's unw_set_reg, which a personality calls to set a landing pad, reads the header of the
   frame's image (is it arm64e, whose return addresses are signed?) without a test for none: it crashes. So the other way
   (macOS 14 and later): the unwinder asks a function of ours for the tables of an address, and gets with them a header,
   one of plain arm64. It keeps the FDEs it finds, by that header: each registration has its own, to take them back by.
   Without that interface (macOS before 14) it is __register_frame. */
struct unw_dynamic_unwind_sections {   /* (libunwind's own header, which the SDK does not have) */
	uintptr_t dso_base, dwarf_section;
	size_t dwarf_section_length;
	uintptr_t compact_unwind_section;
	size_t compact_unwind_section_length;
};
typedef int FindSections(uintptr_t, struct unw_dynamic_unwind_sections *);
extern int __unw_add_find_dynamic_unwind_sections(FindSections *) __attribute__((weak_import));
extern int __unw_remove_find_dynamic_unwind_sections(FindSections *) __attribute__((weak_import));
extern void __unw_remove_dynamic_fde(uintptr_t) __attribute__((weak_import));

typedef struct {
	struct mach_header_64 h;
	rb_node_t node;
	uintptr_t lo, hi;   /* the code */
	const unsigned char *p;
	size_t len;
} Frames;

static int
framescmp(void *u, const void *a, const void *b)
{
	const Frames *x = a, *y = b;

	(void)u;
	return x->lo < y->lo ? -1 : x->lo > y->lo;
}

static int
framesat(void *u, const void *a, const void *key)
{
	const Frames *x = a;
	uintptr_t v = *(const uintptr_t *)key;

	(void)u;
	return x->hi <= v ? -1 : x->lo > v;
}

/* The unwinder calls findframes with a lock of its own held, which adding and removing findframes takes too: that is done
   with findlock held, never frameslock. */
static const rb_tree_ops_t framesops = {framescmp, framesat, offsetof(Frames, node), 0};
static rb_tree_t frames;
static int framesinit;
static pthread_rwlock_t frameslock = PTHREAD_RWLOCK_INITIALIZER;
static size_t nfind;
static pthread_mutex_t findlock = PTHREAD_MUTEX_INITIALIZER;

static int
findframes(uintptr_t pc, struct unw_dynamic_unwind_sections *r)
{
	Frames *f;

	pthread_rwlock_rdlock(&frameslock);
	f = framesinit ? rb_tree_find_node(&frames, &pc) : 0;
	if (f) {
		memset(r, 0, sizeof *r);
		r->dso_base = (uintptr_t)&f->h;
		r->dwarf_section = (uintptr_t)f->p;
		r->dwarf_section_length = f->len;
	}
	pthread_rwlock_unlock(&frameslock);
	return f != 0;
}

static int
hasfind(void)
{
	return __unw_add_find_dynamic_unwind_sections && __unw_remove_find_dynamic_unwind_sections && __unw_remove_dynamic_fde;
}

static void
eachfde(const unsigned char *p, void (*f)(const void *))
{
	uint32_t n, id;

	for (; memcpy(&n, p, 4), n; p += 4 + n) {
		memcpy(&id, p + 4, 4);
		if (id)   /* (0: a CIE) */
			f(p);
	}
}

void
qos_addframes(void *p, const void *code, size_t len)
{
	Frames *f;
	uint32_t n;

	if (!hasfind()) {
		eachfde(p, __register_frame);
		return;
	}
	f = calloc(1, sizeof *f);
	if (!f)
		abort();
	f->h.magic = MH_MAGIC_64;
	f->h.cputype = CPU_TYPE_ARM64;
	f->h.cpusubtype = CPU_SUBTYPE_ARM64_ALL;
	f->h.filetype = MH_DYLIB;
	f->lo = (uintptr_t)code;
	f->hi = f->lo + len;
	f->p = p;
	while (memcpy(&n, f->p + f->len, 4), n)
		f->len += 4 + n;
	pthread_mutex_lock(&findlock);
	if (!nfind++ && __unw_add_find_dynamic_unwind_sections(findframes) != 0) {
		fprintf(stderr, "qbemir: the unwinder takes no more tables\n");
		abort();
	}
	pthread_mutex_unlock(&findlock);
	pthread_rwlock_wrlock(&frameslock);
	if (!framesinit) {
		rb_tree_init(&frames, &framesops);
		framesinit = 1;
	}
	if (rb_tree_insert_node(&frames, f) != f)
		abort();   /* (code still registered was freed) */
	pthread_rwlock_unlock(&frameslock);
}

void
qos_delframes(void *p, const void *code)
{
	uintptr_t pc = (uintptr_t)code;
	Frames *f;

	if (!hasfind()) {
		eachfde(p, __deregister_frame);
		return;
	}
	pthread_rwlock_wrlock(&frameslock);
	f = rb_tree_find_node(&frames, &pc);
	if (f)
		rb_tree_remove_node(&frames, f);
	pthread_rwlock_unlock(&frameslock);
	if (!f)
		return;
	__unw_remove_dynamic_fde((uintptr_t)&f->h);
	free(f);
	pthread_mutex_lock(&findlock);
	if (!--nfind)   /* (this library may be unloaded) */
		__unw_remove_find_dynamic_unwind_sections(findframes);
	pthread_mutex_unlock(&findlock);
}

int
qbemir_gdb_wanted(void)
{
	return 0;
}

void *
qbemir_gdb_add(size_t n, const char *const *name, uint8_t *const *code, const size_t *len, const unsigned char *const *frame)
{
	return qbemir_gdb_addx(n, name, code, len, frame, 0);
}

void *
qbemir_gdb_addx(size_t n, const char *const *name, uint8_t *const *code, const size_t *len,
                const unsigned char *const *frame, const QbemirGdbExtra *x)
{
	(void)n, (void)name, (void)code, (void)len, (void)frame, (void)x;
	return 0;
}

void
qbemir_gdb_remove(void *p)
{
	(void)p;
}

/* ---- assembly text loaded in process ----
   Laid out as qbemir-elf.c does it: one mapping with the sections of __TEXT, a stub per far call and a GOT slot per GOT
   reference, made read and execute once the relocations are applied; then, from the next page, the other sections. */

enum { STUB = 16 };

struct AsmObj {
	unsigned char *mem;
	size_t len;
	struct nlist_64 *sym;
	size_t nsym;
	char *str;
	size_t nstr;
	uintptr_t *addr;      /* each symbol's address */
	unsigned char *ehf;   /* its __eh_frame, registered with the unwinder */
};

typedef struct {
	const unsigned char *f;   /* the file */
	size_t n;
	const struct section_64 **sect;   /* its sections, from 1, as symbols and relocations number them */
	size_t *at;                       /* each one's offset in the mapping, or NOTLOADED */
	size_t nsect;
	unsigned char *stub, *got;        /* the next stub; the GOT slots */
	size_t ngot;
	char *err;
	size_t nerr;
} Load;

#define NOTLOADED ((size_t)-1)

static const char *
symname(AsmObj *o, size_t i)
{
	return o->sym[i].n_un.n_strx < o->nstr ? o->str + o->sym[i].n_un.n_strx : "";
}

static uint32_t get32(const unsigned char *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void put32(unsigned char *p, uint32_t v) { memcpy(p, &v, 4); }

/* a GOT slot holding v: the one an earlier relocation took, or a new one */
static uintptr_t
gotslot(Load *l, uintptr_t v)
{
	size_t k = 0;

	for (; k < l->ngot; k++)
		if (memcmp(l->got + 8 * k, &v, 8) == 0)
			break;
	if (k == l->ngot) {
		memcpy(l->got + 8 * k, &v, 8);
		l->ngot++;
	}
	return (uintptr_t)(l->got + 8 * k);
}

/* the address r refers to: a symbol's; or, r_extern 0, its section's, less the section's address in the object (what is
   stored in place is an address there). 0 when it is not one of these */
static int
target(Load *l, AsmObj *o, const struct relocation_info *r, uintptr_t *v)
{
	if (r->r_extern) {
		if (r->r_symbolnum >= o->nsym)
			return 0;
		const struct nlist_64 *y = &o->sym[r->r_symbolnum];
		if ((y->n_type & N_TYPE) == N_SECT && (!y->n_sect || y->n_sect > l->nsect || l->at[y->n_sect] == NOTLOADED))
			return 0;
		*v = o->addr[r->r_symbolnum];
		return 1;
	}
	if (!r->r_symbolnum || r->r_symbolnum > l->nsect || l->at[r->r_symbolnum] == NOTLOADED)
		return 0;
	*v = (uintptr_t)o->mem + l->at[r->r_symbolnum] - (uintptr_t)l->sect[r->r_symbolnum]->addr;
	return 1;
}

/* log2 of the bytes an instruction with a 12-bit page offset loads or stores (its offset counts these); an add: 0 */
static int
scale(uint32_t w)
{
	if ((w & 0x3b000000) != 0x39000000)
		return 0;
	return (w & 0x04800000) == 0x04800000 ? 4 : (int)(w >> 30);
}

/* the relocations of section s, loaded at base */
static int
relocate(Load *l, AsmObj *o, const struct section_64 *s, unsigned char *base)
{
	const unsigned char *rel = l->f + s->reloff;
	int64_t add = 0;           /* ARM64_RELOC_ADDEND: the next relocation's */
	uintptr_t sub = 0, v;      /* ARM64_RELOC_SUBTRACTOR: what the next one subtracts */
	int hassub = 0;

	for (uint32_t k = 0; k < s->nreloc; k++) {
		struct relocation_info r;
		memcpy(&r, rel + k * sizeof r, sizeof r);
		size_t size = (size_t)1 << r.r_length;
		unsigned char *p = base + r.r_address;
		int64_t d;
		if (r.r_address < 0 || (r.r_address & (int32_t)R_SCATTERED) || (uint64_t)r.r_address + size > s->size) {
			asm_err(l->err, l->nerr, "inline asm: a bad relocation");
			return -1;
		}
		if (r.r_type == ARM64_RELOC_ADDEND) {
			add = (int32_t)(r.r_symbolnum << 8) >> 8;   /* (24 bits, signed) */
			continue;
		}
		if (!target(l, o, &r, &v)) {
			asm_err(l->err, l->nerr, "inline asm: a reference to a section not loaded is not supported");
			return -1;
		}
		const char *nm = r.r_extern ? symname(o, r.r_symbolnum) : "a section";
		switch (r.r_type) {
		case ARM64_RELOC_SUBTRACTOR:
			sub = v;
			hassub = 1;
			continue;
		case ARM64_RELOC_UNSIGNED:
			if (size == 8) {
				uint64_t x;
				memcpy(&x, p, 8);
				x += v - (hassub ? sub : 0);
				memcpy(p, &x, 8);
			} else if (size == 4) {
				d = (int32_t)get32(p) + (int64_t)(v - (hassub ? sub : 0));
				if (d != (int32_t)d && (hassub || (uint64_t)d > UINT32_MAX))
					goto far;
				put32(p, (uint32_t)d);
			} else
				goto unknown;
			break;
		case ARM64_RELOC_BRANCH26:
			v += (uintptr_t)add;
			d = (int64_t)(v - (uintptr_t)p);
			if (d < -((int64_t)1 << 27) || d >= (int64_t)1 << 27) {   /* (x16: a linker's veneer uses it too) */
				put32(l->stub, 0x58000050);       /* ldr x16, 8 */
				put32(l->stub + 4, 0xd61f0200);   /* br x16 */
				memcpy(l->stub + 8, &v, 8);
				d = (int64_t)(l->stub - p);
				l->stub += STUB;
				if (d >= (int64_t)1 << 27)
					goto far;
			}
			put32(p, (get32(p) & 0xfc000000) | ((uint32_t)(d >> 2) & 0x03ffffff));
			break;
		case ARM64_RELOC_GOT_LOAD_PAGE21:
			v = gotslot(l, v);
			/* fall through */
		case ARM64_RELOC_PAGE21:
			v += (uintptr_t)add;
			d = (int64_t)((v & ~(uintptr_t)0xfff) - ((uintptr_t)p & ~(uintptr_t)0xfff)) >> 12;
			if (d < -((int64_t)1 << 20) || d >= (int64_t)1 << 20)
				goto far;
			put32(p, (get32(p) & 0x9f00001f) | ((uint32_t)d & 3) << 29 | ((uint32_t)(d >> 2) & 0x7ffff) << 5);
			break;
		case ARM64_RELOC_GOT_LOAD_PAGEOFF12:
			v = gotslot(l, v);
			/* fall through */
		case ARM64_RELOC_PAGEOFF12: {
			int sc = scale(get32(p));
			v += (uintptr_t)add;
			if (v & (((uintptr_t)1 << sc) - 1))
				goto far;
			put32(p, (get32(p) & ~((uint32_t)0xfff << 10)) | (uint32_t)((v & 0xfff) >> sc) << 10);
			break;
		}
		case ARM64_RELOC_POINTER_TO_GOT:
			v = gotslot(l, v);
			if (r.r_pcrel && size == 4) {
				d = (int64_t)(v - (uintptr_t)p);
				if (d != (int32_t)d)
					goto far;
				put32(p, (uint32_t)d);
			} else if (!r.r_pcrel && size == 8)
				memcpy(p, &v, 8);
			else
				goto unknown;
			break;
		default:
		unknown:
			asm_err(l->err, l->nerr, "inline asm: relocation type %u (of %s) is not supported", (unsigned)r.r_type, nm);
			return -1;
		far:
			asm_err(l->err, l->nerr, "inline asm: %s is out of reach of relocation type %u (not supported)", nm,
			        (unsigned)r.r_type);
			return -1;
		}
		add = 0;
		hassub = 0;
	}
	return 0;
}

/* whether [off, off + len) is in the file */
static int inside(const Load *l, uint64_t off, uint64_t len) { return off <= l->n && len <= l->n - off; }

/* the load commands: the sections and the symbol table. 0: not an arm64 object */
static int
readobj(Load *l, const struct symtab_command **st)
{
	const struct mach_header_64 *h = (const void *)l->f;
	size_t off = sizeof *h;

	if (l->n < sizeof *h || h->magic != MH_MAGIC_64 || h->cputype != CPU_TYPE_ARM64 || h->filetype != MH_OBJECT)
		return 0;
	for (uint32_t c = 0; c < h->ncmds; c++) {
		const struct load_command *lc = (const void *)(l->f + off);
		if (!inside(l, off, sizeof *lc) || lc->cmdsize < sizeof *lc || !inside(l, off, lc->cmdsize))
			return 0;
		if (lc->cmd == LC_SYMTAB && lc->cmdsize >= sizeof **st)
			*st = (const void *)lc;
		else if (lc->cmd == LC_SEGMENT_64) {
			const struct segment_command_64 *sg = (const void *)lc;
			const struct section_64 *s = (const void *)(sg + 1);
			if (l->sect || lc->cmdsize < sizeof *sg || sg->nsects > (lc->cmdsize - sizeof *sg) / sizeof *s)
				return 0;
			l->sect = calloc(sg->nsects + 1, sizeof *l->sect);
			l->at = calloc(sg->nsects + 1, sizeof *l->at);
			if (!l->sect || !l->at)
				return 0;
			l->nsect = sg->nsects;
			for (size_t i = 1; i <= l->nsect; i++) {
				l->sect[i] = s + i - 1;
				l->at[i] = NOTLOADED;
				if (s[i - 1].align > 14 || !inside(l, s[i - 1].reloff, (uint64_t)s[i - 1].nreloc * sizeof(struct relocation_info)))
					return 0;
			}
		}
		off += lc->cmdsize;
	}
	return l->sect && *st && inside(l, (*st)->symoff, (uint64_t)(*st)->nsyms * sizeof(struct nlist_64))
	    && inside(l, (*st)->stroff, (*st)->strsize);
}

static int
zerofill(const struct section_64 *s)
{
	return (s->flags & SECTION_TYPE) == S_ZEROFILL || (s->flags & SECTION_TYPE) == S_GB_ZEROFILL;
}

AsmObj *
asmobj_load(const char *text, size_t len, const char *cachedir, void *(*look)(void *, const char *), void *arg,
            int gdb, char *err, size_t nerr)
{
	size_t ro = 0, rw = 0, nstub = 0, ngot = 0, pg = (size_t)sysconf(_SC_PAGESIZE), ehx = 0;
	const struct symtab_command *st = 0;
	Load l = {.err = err, .nerr = nerr};
	unsigned char *f;
	AsmObj *o = 0;
	int ok = 0;

	(void)gdb;
	if (!(f = asm_assemble(text, len, cachedir, &l.n, err, nerr)))
		return 0;
	l.f = f;
	if (!readobj(&l, &st)) {
		asm_err(err, nerr, "inline asm: the assembler's object is not an arm64 Mach-O object");
		goto out;
	}
	if (!(o = calloc(1, sizeof *o)))
		goto out;
	/* the layout: __TEXT's sections (pass 0), then the others (pass 1) */
	for (int pass = 0; pass < 2; pass++)
		for (size_t i = 1; i <= l.nsect; i++) {
			const struct section_64 *s = l.sect[i];
			size_t a = (size_t)1 << s->align, *end = pass ? &rw : &ro;
			int type = s->flags & SECTION_TYPE;
			if (strncmp(s->segname, "__LD", 16) == 0 || strncmp(s->segname, "__DWARF", 16) == 0 || (s->flags & S_ATTR_DEBUG)
			    || (strncmp(s->segname, "__TEXT", 16) != 0) != pass)
				continue;
			if (type == S_MOD_INIT_FUNC_POINTERS || type == S_MOD_TERM_FUNC_POINTERS || type == S_INIT_FUNC_OFFSETS
			    || (type >= S_THREAD_LOCAL_REGULAR && type <= S_THREAD_LOCAL_INIT_FUNCTION_POINTERS)) {
				asm_err(err, nerr, "inline asm: section %.16s,%.16s is not supported", s->segname, s->sectname);
				goto out;
			}
			if (!zerofill(s) && !inside(&l, s->offset, s->size)) {
				asm_err(err, nerr, "inline asm: a bad section");
				goto out;
			}
			*end = (*end + a - 1) / a * a;
			l.at[i] = *end;
			*end += s->size;
			if (strncmp(s->sectname, "__eh_frame", 16) == 0 && s->size) {
				ehx = i;
				*end += 4;   /* (the zero word that ends it) */
			}
			for (uint32_t r = 0; r < s->nreloc; r++) {
				struct relocation_info x;
				memcpy(&x, f + s->reloff + r * sizeof x, sizeof x);
				nstub += x.r_type == ARM64_RELOC_BRANCH26;
				ngot += x.r_type == ARM64_RELOC_GOT_LOAD_PAGE21 || x.r_type == ARM64_RELOC_GOT_LOAD_PAGEOFF12
				        || x.r_type == ARM64_RELOC_POINTER_TO_GOT;
			}
		}
	/* the symbol table outlives the file's bytes */
	o->nsym = st->nsyms;
	o->nstr = st->strsize;
	o->sym = malloc(o->nsym * sizeof *o->sym + 1);
	o->str = malloc(o->nstr + 1);
	o->addr = calloc(o->nsym + 1, sizeof *o->addr);
	if (!o->sym || !o->str || !o->addr)
		goto out;
	memcpy(o->sym, f + st->symoff, o->nsym * sizeof *o->sym);
	memcpy(o->str, f + st->stroff, o->nstr);
	o->str[o->nstr] = 0;
	size_t stubs = (ro + 15) / 16 * 16, got = stubs + nstub * STUB, rwat = (got + ngot * 8 + pg - 1) / pg * pg;
	o->len = rwat + (rw + pg - 1) / pg * pg;
	if (!o->len)
		o->len = pg;
	for (size_t i = 1; i <= l.nsect; i++)
		if (l.at[i] != NOTLOADED && strncmp(l.sect[i]->segname, "__TEXT", 16) != 0)
			l.at[i] += rwat;
	/* the symbols the text does not define: qbemir's resolver (the IL's definitions), then the process */
	for (size_t i = 0; i < o->nsym; i++) {
		struct nlist_64 *y = &o->sym[i];
		const char *nm = symname(o, i);
		void *p;
		if ((y->n_type & N_STAB) || (y->n_type & N_TYPE) != N_UNDF)
			continue;
		if (y->n_value) {
			asm_err(err, nerr, "inline asm: common symbol %s is not supported", nm);
			goto out;
		}
		nm += *nm == '_';
		if (!(p = look(arg, nm)) && !(p = dlsym(RTLD_DEFAULT, nm)) && !(y->n_desc & N_WEAK_REF)) {
			asm_err(err, nerr, "inline asm: undefined symbol %s", nm);
			goto out;
		}
		o->addr[i] = (uintptr_t)p;
	}
	/* the mapping: near the data the code reaches by adrp, if any (a call's target may be anywhere) */
	uintptr_t near = 0;
	for (size_t i = 1; i <= l.nsect && !near; i++)
		for (uint32_t r = 0; l.at[i] != NOTLOADED && r < l.sect[i]->nreloc && !near; r++) {
			struct relocation_info x;
			memcpy(&x, f + l.sect[i]->reloff + r * sizeof x, sizeof x);
			if (x.r_type == ARM64_RELOC_PAGE21 && x.r_extern && x.r_symbolnum < o->nsym
			    && (o->sym[x.r_symbolnum].n_type & N_TYPE) == N_UNDF)
				near = o->addr[x.r_symbolnum];
		}
	o->mem = MAP_FAILED;
	for (int t = 0; near && t < 2 && o->mem == MAP_FAILED; t++) {
		uintptr_t hint = (near & ~(uintptr_t)(pg - 1)) + (t ? -((uintptr_t)1 << 30) : (uintptr_t)1 << 30);
		o->mem = mmap((void *)hint, o->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
		if (o->mem != MAP_FAILED && llabs((long long)((uintptr_t)o->mem - near)) >= (long long)3 << 30) {
			munmap(o->mem, o->len);
			o->mem = MAP_FAILED;
		}
	}
	if (o->mem == MAP_FAILED)
		o->mem = mmap(0, o->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	if (o->mem == MAP_FAILED) {
		o->mem = 0;
		asm_err(err, nerr, "inline asm: no memory for the code");
		goto out;
	}
	for (size_t i = 1; i <= l.nsect; i++)
		if (l.at[i] != NOTLOADED && !zerofill(l.sect[i]))
			memcpy(o->mem + l.at[i], f + l.sect[i]->offset, l.sect[i]->size);
	for (size_t i = 0; i < o->nsym; i++) {
		struct nlist_64 *y = &o->sym[i];
		if (y->n_type & N_STAB)
			continue;
		if ((y->n_type & N_TYPE) == N_ABS)
			o->addr[i] = y->n_value;
		else if ((y->n_type & N_TYPE) == N_SECT && y->n_sect && y->n_sect <= l.nsect && l.at[y->n_sect] != NOTLOADED)
			o->addr[i] = (uintptr_t)o->mem + l.at[y->n_sect] + (uintptr_t)(y->n_value - l.sect[y->n_sect]->addr);
	}
	l.stub = o->mem + stubs;
	l.got = o->mem + got;
	for (size_t i = 1; i <= l.nsect; i++)
		if (l.at[i] != NOTLOADED && relocate(&l, o, l.sect[i], o->mem + l.at[i]) != 0)
			goto out;
	if (rwat) {
		__builtin___clear_cache((char *)o->mem, (char *)o->mem + rwat);
		if (mprotect(o->mem, rwat, PROT_READ | PROT_EXEC) != 0) {
			asm_err(err, nerr, "inline asm: cannot make the code executable");
			goto out;
		}
	}
	if (ehx) {
		o->ehf = o->mem + l.at[ehx];
		qos_addframes(o->ehf, o->mem, o->len);
	}
	ok = 1;
out:
	free(l.sect);
	free(l.at);
	free(f);
	if (!ok) {
		asmobj_free(o);
		o = 0;
	}
	return o;
}

void *
asmobj_sym(AsmObj *o, const char *name)
{
	for (size_t i = 0; i < o->nsym; i++) {
		const char *nm = symname(o, i);
		if (!(o->sym[i].n_type & N_STAB) && (o->sym[i].n_type & N_TYPE) != N_UNDF && *nm == '_' && strcmp(nm + 1, name) == 0)
			return (void *)o->addr[i];
	}
	return 0;
}

void
asmobj_free(AsmObj *o)
{
	if (!o)
		return;
	if (o->ehf)
		qos_delframes(o->ehf, o->mem);
	if (o->mem)
		munmap(o->mem, o->len);
	free(o->sym);
	free(o->str);
	free(o->addr);
	free(o);
}
