/*
nfcxx_layout.c -- the class layout dump: a back end for the EDG front end that prints, for each class, struct and union
of the primary source file, where its members, base subobjects and vtable pointer lie in the object. It serves the
nfcxx spellings of the compilers' dump options (scripts/nfcxx-layout-dump.rb, scripts/nfcxx.rb):

  -fdump-record-layouts   (clang -cc1)     the record layouts
  -fdump-vtable-layouts   (clang -cc1)     the virtual function tables
  -fdump-lang-class=FILE  (gcc)            the class report, written to FILE (stdout or stderr: the stream)
  /d1reportAllClassLayout (MSVC)           the report for every class
  /d1reportSingleClassLayout<C> (MSVC)     the report for class C

The sizes, alignments and offsets are EDG's: the Itanium C++ ABI of the target the front end is configured for
(x86-64 Linux). The text is nfcxx's own, shaped like clang's record layout; it is not byte-for-byte the output of
gcc, clang or MSVC.

The driver sets these in the environment before it runs the front end (scripts/setup-layout-edg.sh builds it):

  NFCXX_LAYOUT_RECORDS   1 to print the record layouts
  NFCXX_LAYOUT_VTABLES   1 to print the virtual function tables
  NFCXX_LAYOUT_CLASS     a class name: only that class (empty: every class)
  NFCXX_LAYOUT_ALL       1 to include the classes of the headers too (empty: the primary source file only)

Output goes to stdout, one block per class, in declaration order:

  *** Layout of class X
  offset | member
       0 | (vtable pointer)
       0 | (base A)
       8 | char m1
      12 | int m2
         | [sizeof=16, align=8]

A bit-field is printed as offset:bit-offset, its width in brackets. A virtual base has no offset in the object: it is
printed with "-".

Vtable blocks list the virtual member functions the class declares, in declaration order, one per entry; an entry a
class overrides is still listed with the class that declares it, so the slots of inherited functions are not numbered
here (the table is "as declared", not the ABI's slot order).

Limitations: class templates and their instances are not printed (their patterns are not complete classes); a
nested class is printed as a member of the class that declares it, not expanded; a member whose type is spelled
approximately (an array of a class is "struct N [k]", a function pointer is "fn *").
*/

#include "basic_hdrs.h"
#include "fe_common.h"
#include "il.h"
#include "types.h"
#include "const_ints.h"
#include "il_to_str.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

USING_NAMESPACE_EDG

#define NFL_MAX_ENTRIES 1024

/* One printed line of a class: its byte offset, its bit offset within that byte (bit-fields), and its text. */
typedef struct {
  unsigned long long offset;
  int bit;
  int bits;      /* the width of a bit-field, else 0 */
  int seq;       /* declaration order: the tie-break of equal offsets */
  char text[256];
} nfl_entry;

static nfl_entry nfl_entries[NFL_MAX_ENTRIES];
static int nfl_n;

static int nfl_records;
static int nfl_vtables;
static const char *nfl_only_class;   /* NULL: every class */
static int nfl_all_files;            /* 1: the classes of the headers too */

/* The source spelling of an entity (as nfcxx_decl.c reads it). */
static const char *nfl_name(a_source_correspondence *corr)
{
  if (corr->name_has_been_mangled && corr->unmangled_name_or_mangled_encoding != NULL) {
    return corr->unmangled_name_or_mangled_encoding;
  }
  return corr->name;
}

/* Is the declaration in the primary source file (or anywhere, with nfl_all_files)? */
static a_boolean nfl_in_scope(a_source_correspondence *corr)
{
  a_const_char *file_name, *full_name;
  a_boolean at_end;
  a_line_number line = 0;
  a_source_file_ptr sfp;

  if (nfl_all_files) return TRUE;
  if (corr->decl_position.seq == 0) return FALSE;
  sfp = conv_seq_to_file_and_line(corr->decl_position.seq, &file_name, &full_name, &line, &at_end);
  return sfp == il_header.primary_source_file;
}

/* A short spelling of a field's type: builtin names, pointers, arrays, and the names of classes and enumerations. */
static void nfl_spell(a_type_ptr type, char *buf, size_t cap)
{
  a_type_ptr t;
  char inner[160];

  if (type == NULL) { snprintf(buf, cap, "?"); return; }
  if (type->kind == tk_typeref && type->source_corresp.name != NULL) {
    snprintf(buf, cap, "%s", type->source_corresp.name);
    return;
  }
  t = skip_typerefs(type);
  switch (t->kind) {
    case tk_void: snprintf(buf, cap, "void"); break;
    case tk_integer:
      if (is_enum_type(t) && t->source_corresp.name != NULL) snprintf(buf, cap, "enum %s", t->source_corresp.name);
      else snprintf(buf, cap, "%s", is_bool_type(t) ? "bool" : int_type_name(t));
      break;
    case tk_float: snprintf(buf, cap, "%s", float_kind_name(t->variant.float_kind, FALSE)); break;
    case tk_pointer:
      nfl_spell(t->variant.pointer.type, inner, sizeof inner);
      snprintf(buf, cap, "%s *", inner);
      break;
    case tk_array:
      nfl_spell(t->variant.array.element_type, inner, sizeof inner);
      snprintf(buf, cap, "%s [%llu]", inner, (unsigned long long)t->variant.array.variant.number_of_elements);
      break;
    case tk_class: snprintf(buf, cap, "class %s", t->source_corresp.name ? t->source_corresp.name : "?"); break;
    case tk_struct: snprintf(buf, cap, "struct %s", t->source_corresp.name ? t->source_corresp.name : "?"); break;
    case tk_union: snprintf(buf, cap, "union %s", t->source_corresp.name ? t->source_corresp.name : "?"); break;
    case tk_routine: snprintf(buf, cap, "fn"); break;
    default: snprintf(buf, cap, "?"); break;
  }
}

static void nfl_add(unsigned long long offset, int bit, int bits, const char *text)
{
  nfl_entry *e;
  if (nfl_n >= NFL_MAX_ENTRIES) return;
  e = &nfl_entries[nfl_n];
  e->offset = offset;
  e->bit = bit;
  e->bits = bits;
  e->seq = nfl_n;
  snprintf(e->text, sizeof e->text, "%s", text);
  nfl_n++;
}

static int nfl_cmp(const void *a, const void *b)
{
  const nfl_entry *x = static_cast<const nfl_entry *>(a);
  const nfl_entry *y = static_cast<const nfl_entry *>(b);
  if (x->offset != y->offset) return x->offset < y->offset ? -1 : 1;
  if (x->bit != y->bit) return x->bit < y->bit ? -1 : 1;
  return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/* Does the class's own object start with a vtable pointer that no non-virtual base already supplies? */
static a_boolean nfl_own_vptr(a_type_ptr type)
{
  a_base_class_ptr bcp;
  if (!needs_virtual_function_table(type)) return FALSE;
  for (bcp = direct_base_classes_of(type); bcp != NULL; bcp = bcp->next_direct) {
    if (!bcp->is_virtual && needs_virtual_function_table(bcp->type)) return FALSE;
  }
  return TRUE;
}

static const char *nfl_keyword(a_type_ptr type)
{
  if (type->kind == tk_union) return "union";
  if (type->kind == tk_struct) return "struct";
  return "class";
}

/* The member declarations, in declaration order, of a complete class. */
static void nfl_print_records(a_type_ptr type, const char *name)
{
  a_base_class_ptr bcp;
  an_il_entity_list_entry_ptr entry;
  a_field_ptr field;
  char spelled[200];
  char line[300];
  int i;

  nfl_n = 0;
  if (nfl_own_vptr(type)) {
    nfl_add(0, 0, 0, "(vtable pointer)");
  }
  for (bcp = direct_base_classes_of(type); bcp != NULL; bcp = bcp->next_direct) {
    if (bcp->is_virtual) {
      snprintf(line, sizeof line, "(virtual base %s)", bcp->type->source_corresp.name ? bcp->type->source_corresp.name : "?");
      nfl_add(~0ULL, 0, 0, line);
    } else {
      snprintf(line, sizeof line, "(base %s)", bcp->type->source_corresp.name ? bcp->type->source_corresp.name : "?");
      nfl_add((unsigned long long)bcp->offset, 0, 0, line);
    }
  }
  for (entry = class_type_supp(type)->member_declarations; entry != NULL; entry = entry->next) {
    if (entry->entity.kind != iek_field) continue;
    field = (a_field_ptr)entry->entity.ptr;
    if (field->bit_size != 0) {
      snprintf(spelled, sizeof spelled, "%s", nfl_name(&field->source_corresp) ? nfl_name(&field->source_corresp) : "(unnamed)");
      snprintf(line, sizeof line, "%s : %d", spelled, (int)field->bit_size);
      nfl_add((unsigned long long)field->offset, (int)field->offset_bit_remainder, (int)field->bit_size, line);
    } else {
      char typebuf[160];
      nfl_spell(field->type, typebuf, sizeof typebuf);
      snprintf(line, sizeof line, "%s %s", typebuf, nfl_name(&field->source_corresp) ? nfl_name(&field->source_corresp) : "(unnamed)");
      nfl_add((unsigned long long)field->offset, 0, 0, line);
    }
  }
  qsort(nfl_entries, (size_t)nfl_n, sizeof nfl_entries[0], nfl_cmp);
  printf("*** Layout of %s %s\n", nfl_keyword(type), name);
  printf("  offset | member\n");
  for (i = 0; i < nfl_n; i++) {
    nfl_entry *e = &nfl_entries[i];
    if (e->offset == ~0ULL) printf("       - | %s\n", e->text);
    else if (e->bits != 0) printf("  %5llu:%d | %s [%d bits]\n", e->offset, e->bit, e->text, e->bits);
    else printf("  %5llu | %s\n", e->offset, e->text);
  }
  printf("     | [sizeof=%llu, align=%llu]\n\n", (unsigned long long)type->size, (unsigned long long)type->alignment);
}

/* The virtual member functions a class declares, in declaration order. */
static void nfl_print_vtable(a_type_ptr type, const char *name)
{
  an_il_entity_list_entry_ptr entry;
  a_routine_ptr rout;
  const char *rname;
  int n = 0;

  if (!needs_virtual_function_table(type)) return;
  printf("*** Virtual functions of %s %s\n", nfl_keyword(type), name);
  for (entry = class_type_supp(type)->member_declarations; entry != NULL; entry = entry->next) {
    if (entry->entity.kind != iek_routine) continue;
    rout = (a_routine_ptr)entry->entity.ptr;
    if (!rout->is_virtual) continue;
    rname = nfl_name(&rout->source_corresp);
    printf("  %3d | %s::%s%s\n", n, name, rname ? rname : "?", rout->is_pure ? " = 0" : "");
    n++;
  }
  printf("  (%d declared)\n\n", n);
}

/* Print the layouts of the complete classes in one scope; nested scopes (namespaces) recursively. */
static void nfl_visit_scope(a_scope_ptr scope)
{
  a_namespace_ptr ns;
  a_type_ptr type;
  const char *name;

  for (ns = scope->namespaces; ns != NULL; ns = ns->next) {
    if (ns->is_namespace_alias) continue;
    if (ns->variant.assoc_scope != NULL) nfl_visit_scope(ns->variant.assoc_scope);
  }
  for (type = scope->types; type != NULL; type = type->next) {
    if (type->kind != tk_class && type->kind != tk_struct && type->kind != tk_union) continue;
    if (type->variant.class_struct_union.is_template_class) continue;
    if (type->variant.class_struct_union.is_prototype_instantiation) continue;
    if (type->size == 0) continue;   /* a class declared but not defined: an empty class has size 1 */
    name = type->source_corresp.name;
    if (name == NULL || name[0] == '\0') continue;
    if (!nfl_in_scope(&type->source_corresp)) continue;
    if (nfl_only_class != NULL && strcmp(nfl_only_class, name) != 0) continue;
    if (nfl_records) nfl_print_records(type, name);
    if (nfl_vtables) nfl_print_vtable(type, name);
  }
}

static int nfl_env_flag(const char *var)
{
  const char *v = getenv(var);
  return v != NULL && v[0] != '\0' && v[0] != '0';
}

namespace edg {

/* Entry point called by the front end once the file-scope IL is complete. */
void back_end(void)
{
  const char *cls = getenv("NFCXX_LAYOUT_CLASS");
  nfl_records = nfl_env_flag("NFCXX_LAYOUT_RECORDS");
  nfl_vtables = nfl_env_flag("NFCXX_LAYOUT_VTABLES");
  nfl_all_files = nfl_env_flag("NFCXX_LAYOUT_ALL");
  nfl_only_class = (cls != NULL && cls[0] != '\0') ? cls : NULL;
  if (!nfl_records && !nfl_vtables) nfl_records = 1;
  nfl_visit_scope(il_header.primary_scope);
  fflush(stdout);
}

}  /* namespace edg */
