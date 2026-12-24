/* The IL reader (tools/qbe-mir/il-parse.c; tests/qbe-mir/reader.sh): what it refuses, each with its message, in one process
   and one context, which goes on taking units afterwards; and what it takes that QBE's tests do not have. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qbemir.h"

#define F(body) "function w $f(w %x, l %p) {\n@start\n" body "}\n"

static const struct { const char *il, *msg; } bad[] = {
	/* the lexer */
	{"function $f() {\n@start\n\tret !\n}\n", "line 3: invalid character !"},
	{"\n\nfunktion $f() {\n", "line 3: unknown keyword funktion"},
	{"data $x = { b \"abc", "unterminated string"},
	{"data $x = { b \"abc\\\"", "unterminated string"},
	{"data $x = { s s_1.2.3 }", "invalid floating point constant 1.2.3"},
	{"data $x = { s s_ }", "invalid floating point constant"},
	{"data $x = { w - 1 }", "integer expected after -"},
	{"%", "invalid character"},
	{"data $x = { w 1 } $", "invalid character"},
	/* the end of the text, everywhere */
	{"export", "only data and function have linkage"},
	{"function", "a class expected, got the end of the file"},
	{"function $f(", "a class expected, got the end of the file"},
	{"function $f() {", "a label or } expected, got the end of the file"},
	{"function $f() {\n@start\n", "a label, an instruction or a jump expected, got the end of the file"},
	{"function $f() {\n@start\n\tret", "got the end of the file"},
	{"type :t = { w", ", or } expected, got the end of the file"},
	{"type :t = { { w } ", "{ expected, got the end of the file"},
	{"data $x = {", "a data item's size expected, got the end of the file"},
	/* definitions */
	{"export type :t = { w }", "only data and function have linkage"},
	{"thread function $f() {\n@s\n\tret\n}", "only data may have thread linkage"},
	{"section \"a\" section \"b\" data $x = { w 1 }", "only one section allowed"},
	{"type :t = { :t }", "undefined type :t"},
	{"type :t = { 16 }", "dark types need alignment"},
	{"data $x = align 3 { w 1 }", "invalid alignment"},
	{"data $x = { w 1 2 :t }", ", or } expected"},
	{"function :u $f() {\n@start\n\tret\n}\n", "undefined type :u"},
	{"function $f() {\n}\n", "empty function"},
	{"function $f(w %a, ..., w %b) {\n@start\n\tret\n}\n", "no parameters allowed after ..."},
	{"function $f(env %a, env %b) {\n@start\n\tret\n}\n", "only one environment allowed"},
	{"function $f(w 1) {\n@start\n\tret\n}\n", "a parameter's name expected"},
	/* blocks and jumps */
	{F("\t%y =w add %x, 1\n"), "last block misses jump"},
	{F("\tret %x\n\tret %x\n"), "line 4: a label or } expected, got ret"},
	{F("\tjmp @start\n"), "invalid jump to the start block"},
	{F("\tjmp @a\n"), "block @a is used undefined"},
	{F("\tjtab %x, @a, @b\n@a\n\tret 0\n"), "block @b is used undefined"},
	{F("\tjtab %x, @a, @a\n@a\n\tret 0\n"), "invalid jtab target"},
	{F("\tjtab %x, @a\n@a\n\tret 0\n"), "jtab without a table"},
	{F("\tjmp @a\n@a\n\tret 0\n@a\n\tret 1\n"), "multiple definitions of block @a"},
	/* instructions */
	{F("\t%y =w add %x\n\tret %y\n"), "missing second operand in add"},
	{F("\t%y =w neg %x, %x\n\tret %y\n"), "no second operand expected in neg"},
	{F("\t%y =w add %x, 1, 2\n\tret %y\n"), "too many operands"},
	{F("\t%y =s rem s_1, s_1\n\tret %x\n"), "invalid instruction type in rem"},
	{F("\t%y =d add %x, d_1\n\tret %x\n"), "invalid type for first operand %x in add"},
	{F("\t%y =w add %none, 1\n\tret %y\n"), "invalid type for first operand %none in add"},
	{F("\t%y =w copy 1\n\t%y =d copy d_1\n\tret %x\n"), "temporary %y is assigned with multiple types"},
	{F("\t%y =w storew %x, %p\n\tret %x\n"), "storew has no result"},
	{F("\tadd %x, 1\n\tret %x\n"), "a label, an instruction or a jump expected, got add"},
	{F("\t%y =w alloc4 4\n\tret %y\n"), "alloc result must be of class l"},
	{F("\tvastart %p\n\tret %x\n"), "cannot use vastart in non-variadic function"},
	{F("\tblit %p, %p, %x\n\tret %x\n"), "invalid blit size"},
	{F("\t%y =sb copy %x\n\tret %x\n"), "size class must be w, l, s, or d"},
	{F("\t%y =d vloadsw %p\n\tret %x\n"), "invalid instruction type in vloadsw"},
	{F("\tret %f\n"), "invalid type for jump argument %f in block @start"},
	/* phis */
	{F("\t%y =w phi @start 1\n\tret %y\n"), "unexpected phi instruction"},
	{F("\tjmp @a\n@a\n\t%z =w copy 1\n\t%y =w phi @start 1\n\tret %y\n"), "unexpected phi instruction"},
	{F("\tjnz %x, @a, @b\n@a\n@b\n\t%y =w phi @a 1\n\tret %y\n"), "predecessors not matched in phi %y"},
	{F("\tjmp @a\n@a\n\t%y =w phi @start 1, @b 2\n\tret %y\n@b\n\tret 0\n"), "predecessors not matched in phi %y"},
	{F("\tjmp @a\n@a\n\t%y =w phi @start 1, @start 1\n\tret %y\n"), "multiple entries for @start in phi %y"},
	{F("\tjmp @a\n@a\n\t%y =d phi @start %x\n\tret %x\n"), "invalid type for operand %x in phi %y"},
	/* exception tables */
	{F("\tehpad 1\n\tret %x\n"), "the start block cannot be a landing pad"},
	{F("\tehtype 0 $t\n\tret %x\n"), "type id expected"},
	{F("\tehspec 1\n\tret %x\n"), "ehspec: unknown type id 1"},
	{F("\tehunwind @a\n\tret %x\n@a\n\tret 0\n"), "@start unwinds to @a, which is not a landing pad"},
	{F("\tjmp @a\n@a\n\tehpad 1\n\tret 0\n"), "@start jumps to a landing pad"},
	{F("\tret %x\n@a\n\tehpad 1 3\n\tret 0\n"), "@a: unknown type id 3"},
	{F("\tret %x\n@a\n\tehpad 1 -1\n\tret 0\n"), "@a: ehspecpad 1 unknown"},
	{F("\tret %x\n@a\n\tehpad 1\n\tehpad 0\n\tret 0\n"), "@a: ehpad given twice"},
	{F("\tehspecpad @a 2\n\tret %x\n@a\n\tehpad 1\n\tret 0\n"), "@a: ehspecpad 1 missing"},
	{F("\tehspecpad @a 1\n\tret %x\n@a\n\tret 0\n"), "is not a landing pad"},
	{F("\tehnoexcept\n\tret %x\n@eh.lp\n\tret 0\n"), "eh.lp and exception table lines together"},
};

/* a phi of n arguments, whose value for x < n is 3 x: QBE's parser stops at 63 */
static char *
bigphi(int n)
{
	char *s = malloc(100 * n + 1000), *p = s;

	p += sprintf(p, "export function w $big(w %%x) {\n@start\n\tjtab %%x, @out");
	for (int i = 0; i < n; i++)
		p += sprintf(p, ", @b%d", i);
	for (int i = 0; i < n; i++)
		p += sprintf(p, "\n@b%d\n\t%%v%d =w mul %%x, 3\n\tjmp @join", i, i);
	p += sprintf(p, "\n@out\n\tret 7\n@join\n\t%%r =w phi ");
	for (int i = 0; i < n; i++)
		p += sprintf(p, "%s@b%d %%v%d", i ? ", " : "", i, i);
	sprintf(p, "\n\tret %%r\n}\n");
	return s;
}

int
main(int argc, char **argv)
{
	int fail = 0, (*big)(int), (*last)(void);
	size_t nbad = sizeof bad / sizeof *bad;
	QbeMir *q = qbemir_new(1);
	char *s;
	/* no end of line after the last }, a comment at the end, an align after a section's flags, names from another function */
	static const char good[] = "section \".x\" \"aw\" data $\"a b\" = align 16 { w 1 2, b \"q\\\"\" 0, z 3, l $f + 4\n}\n"
		"export\nfunction w $last() {\n@start # a comment\n\t%x =w loadsw $\"a b\"\n\tret %x\n}# the end";

	if (argc > 1 && strcmp(argv[1], "--sljit") == 0)
		qbemir_sljit(q, 1);
	for (size_t i = 0; i < nbad; i++) {
		if (qbemir_add_il(q, "bad", bad[i].il, strlen(bad[i].il)) == 0)
			printf("FAIL taken, not refused with \"%s\"\n", bad[i].msg), fail = 1;
		else if (!strstr(qbemir_error(q), bad[i].msg))
			printf("FAIL \"%s\"\n  instead of \"%s\"\n", qbemir_error(q), bad[i].msg), fail = 1;
	}
	s = bigphi(500);
	/* (without its last byte's room: the text need not end with a 0) */
	char *t = malloc(sizeof good - 1);
	memcpy(t, good, sizeof good - 1);
	if (qbemir_add_il(q, "f", F("\tret %x\n"), strlen(F("\tret %x\n"))) || qbemir_add_il(q, "big", s, strlen(s))
	|| qbemir_add_il(q, "empty", "", 0)) {
		printf("FAIL %s\n", qbemir_error(q));
		return 1;
	}
	/* $f is not exported: the last unit has its own */
	char *u = malloc(sizeof good + 100);
	int n = sprintf(u, "%s", F("\tret %x\n"));
	memcpy(u + n, t, sizeof good - 1);
	if (qbemir_add_il(q, "last", u, n + sizeof good - 1) || qbemir_link(q, 1)) {
		printf("FAIL %s\n", qbemir_error(q));
		return 1;
	}
	big = (int (*)(int))qbemir_sym(q, "big");
	last = (int (*)(void))qbemir_sym(q, "last");
	if (big(0) != 0 || big(499) != 1497 || big(500) != 7 || last() != 1)
		printf("FAIL the good units give %d %d %d %d\n", big(0), big(499), big(500), last()), fail = 1;
	if (!fail)
		printf("ok   %zu refused with their messages\n", nbad);
	return fail;
}
