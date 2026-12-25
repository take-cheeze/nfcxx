/* Lowering of the operations on integer _Complex types (be/nfcxx_cint.h), part of EDG's lower_c99.c: by parts and in place,
   `(t1 = a, t2 = b, r[0] = ..., r[1] = ..., r)`, where the floating ones call EDG's runtime. */

typedef struct nfcxx_ci_code {
  an_expr_node_ptr all;   /* the assignments so far */
  a_type_ptr part, wide;  /* the type of the parts, and the one to compute in */
} nfcxx_ci_code;

static void nfcxx_ci_do(nfcxx_ci_code *c, an_expr_node_ptr e) { c->all = c->all == NULL ? e : make_comma_node(c->all, e); }
static a_variable_ptr nfcxx_ci_save(nfcxx_ci_code *c, an_expr_node_ptr e, a_type_ptr type) {
  a_variable_ptr v = make_local_temporary(type);
  nfcxx_ci_do(c, make_var_assignment_expr(v, e));
  return v;
}
static an_expr_node_ptr nfcxx_ci_get(a_variable_ptr v, int imag) {
  an_expr_node_ptr e = var_lvalue_expr(v);
  return rvalue_expr_for_lvalue(imag ? make_imag_part(e) : make_real_part(e));
}
static void nfcxx_ci_set(nfcxx_ci_code *c, a_variable_ptr v, int imag, an_expr_node_ptr e) {
  an_expr_node_ptr to = var_lvalue_expr(v);
  to = imag ? make_imag_part(to) : make_real_part(to);
  nfcxx_ci_do(c, make_assignment_expr(to, (an_expr_operator_kind)eok_assign, add_cast_if_necessary(e, skip_typerefs(to->type))));
}
static an_expr_node_ptr nfcxx_ci_op(nfcxx_ci_code *c, int op, an_expr_node_ptr a, an_expr_node_ptr b) {
  a = add_cast_if_necessary(a, c->wide);
  if (b != NULL) a->next = add_cast_if_necessary(b, c->wide);
  return make_operator_node((an_expr_operator_kind)op, c->wide, a);
}
/* the value in the type of the parts, in a variable */
static a_variable_ptr nfcxx_ci_tmp(nfcxx_ci_code *c, an_expr_node_ptr e) {
  return nfcxx_ci_save(c, add_cast_if_necessary(e, c->part), c->part);
}
static an_expr_node_ptr nfcxx_ci_pick(nfcxx_ci_code *c, a_variable_ptr cond, an_expr_node_ptr a, an_expr_node_ptr b) {
  a_type_ptr type = a->type;
  an_expr_node_ptr test = var_rvalue_expr(cond);
  test->next = node_for_integer_constant(0L, (an_integer_kind)ik_int);
  test = make_operator_node((an_expr_operator_kind)eok_ne, C_mode() ? integer_type((an_integer_kind)ik_int) : bool_type(), test);
  (void)c;
  test->next = a;
  a->next = b;
  return make_operator_node((an_expr_operator_kind)eok_question, type, test);
}
static an_expr_node_ptr nfcxx_ci_compare(int op, an_expr_node_ptr a, an_expr_node_ptr b) {
  a->next = b;
  return make_operator_node((an_expr_operator_kind)op, C_mode() ? integer_type((an_integer_kind)ik_int) : bool_type(), a);
}
/* GCC's steps: nfcxx_cint_divide */
static void nfcxx_ci_divide(nfcxx_ci_code *c, int fk, a_variable_ptr a, a_variable_ptr b, a_variable_ptr r) {
#define V(v) var_rvalue_expr(v)
  a_variable_ptr m[2], v[4], swap, p, q, x, y, ratio, div;
  int i;
  for (i = 0; i < 2; i++) v[i] = nfcxx_ci_tmp(c, nfcxx_ci_get(a, i));
  for (i = 0; i < 2; i++) v[2 + i] = nfcxx_ci_tmp(c, nfcxx_ci_get(b, i));
  for (i = 0; i < 2; i++) {
    m[i] = v[2 + i];
    if (!nfcxx_cint_signed(fk)) continue;
    an_expr_node_ptr zero = add_cast_if_necessary(node_for_integer_constant(0L, (an_integer_kind)ik_int), c->wide);
    a_variable_ptr neg = nfcxx_ci_save(c, add_cast_if_necessary(nfcxx_ci_compare(eok_lt, add_cast_if_necessary(V(v[2 + i]), c->wide), zero),
                                                                integer_type((an_integer_kind)ik_int)), integer_type((an_integer_kind)ik_int));
    m[i] = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, neg, nfcxx_ci_op(c, eok_negate, V(v[2 + i]), NULL), add_cast_if_necessary(V(v[2 + i]), c->wide)));
  }
  swap = nfcxx_ci_save(c, add_cast_if_necessary(nfcxx_ci_compare(eok_lt, add_cast_if_necessary(V(m[0]), c->wide),
                                                                 add_cast_if_necessary(V(m[1]), c->wide)),
                                                integer_type((an_integer_kind)ik_int)), integer_type((an_integer_kind)ik_int));
  p = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, swap, V(v[2]), V(v[3])));
  q = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, swap, V(v[3]), V(v[2])));
  x = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, swap, V(v[0]), V(v[1])));
  y = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, swap, V(v[1]), V(v[0])));
  ratio = nfcxx_ci_tmp(c, nfcxx_ci_op(c, eok_divide, V(p), V(q)));
  div = nfcxx_ci_tmp(c, nfcxx_ci_op(c, eok_add, nfcxx_ci_op(c, eok_multiply, V(p), V(ratio)), V(q)));
  a_variable_ptr re = nfcxx_ci_tmp(c, nfcxx_ci_op(c, eok_add, nfcxx_ci_op(c, eok_multiply, V(x), V(ratio)), V(y)));
  a_variable_ptr yr = nfcxx_ci_tmp(c, nfcxx_ci_op(c, eok_multiply, V(y), V(ratio)));
  a_variable_ptr im = nfcxx_ci_tmp(c, nfcxx_ci_pick(c, swap, nfcxx_ci_op(c, eok_subtract, V(yr), V(x)), nfcxx_ci_op(c, eok_subtract, V(x), V(yr))));
  nfcxx_ci_set(c, r, 0, nfcxx_ci_op(c, eok_divide, V(re), V(div)));
  nfcxx_ci_set(c, r, 1, nfcxx_ci_op(c, eok_divide, V(im), V(div)));
#undef V
}

static int nfcxx_ci_is(a_type_ptr type) {
  type = skip_typerefs(type);
  return type->kind == (a_type_kind)tk_complex && is_cint_kind(type->variant.float_kind);
}

/* An operation whose first operand is of an integer complex type: lowered, 1. The operands are lowered. */
static a_boolean nfcxx_cint_lower(an_expr_node_ptr expr) {
  an_expr_node_ptr o1 = expr->variant.operation.operands, o2;
  int op = (int)expr->variant.operation.kind;
  if (o1 == NULL || !nfcxx_ci_is(o1->type)) return FALSE;
  switch (op) {
    case eok_negate: case eok_xconj: case eok_add: case eok_subtract: case eok_multiply: case eok_divide: case eok_eq: case eok_ne: break;
    default: return FALSE;
  }
  a_type_ptr type = skip_typerefs(o1->type);
  int fk = (int)type->variant.float_kind;
  nfcxx_ci_code code = {NULL, integer_type(nfcxx_cint_int(fk)), NULL}, *c = &code;
  a_variable_ptr a, b = NULL, r;
  an_expr_node_ptr result;
#define A(i) nfcxx_ci_get(a, i)
#define B(i) nfcxx_ci_get(b, i)
#define OP(o, x, y) nfcxx_ci_op(c, eok_##o, x, y)
  code.wide = nfcxx_cint_size(fk) < size_of_type(integer_type((an_integer_kind)ik_int)) ? integer_type((an_integer_kind)ik_int) : code.part;
  o2 = o1->next;
  o1->next = NULL;
  a = nfcxx_ci_save(c, o1, type);
  if (o2 != NULL) b = nfcxx_ci_save(c, o2, type);
  if (op == eok_eq || op == eok_ne) {
    an_expr_node_ptr re = nfcxx_ci_compare(op, A(0), B(0));
    re->next = nfcxx_ci_compare(op, A(1), B(1));
    result = make_operator_node((an_expr_operator_kind)(op == eok_eq ? eok_land : eok_lor), re->type, re);
    result = add_cast_if_necessary(result, expr->type);
  } else {
    r = make_local_temporary(type);
    switch (op) {
      case eok_negate: nfcxx_ci_set(c, r, 0, OP(negate, A(0), NULL)); nfcxx_ci_set(c, r, 1, OP(negate, A(1), NULL)); break;
      case eok_xconj: nfcxx_ci_set(c, r, 0, A(0)); nfcxx_ci_set(c, r, 1, OP(negate, A(1), NULL)); break;
      case eok_add: case eok_subtract:
        nfcxx_ci_set(c, r, 0, nfcxx_ci_op(c, op, A(0), B(0)));
        nfcxx_ci_set(c, r, 1, nfcxx_ci_op(c, op, A(1), B(1)));
        break;
      case eok_multiply:
        nfcxx_ci_set(c, r, 0, OP(subtract, OP(multiply, A(0), B(0)), OP(multiply, A(1), B(1))));
        nfcxx_ci_set(c, r, 1, OP(add, OP(multiply, A(0), B(1)), OP(multiply, A(1), B(0))));
        break;
      default: nfcxx_ci_divide(c, fk, a, b, r); break;
    }
    result = var_rvalue_expr(r);
  }
#undef A
#undef B
#undef OP
  overwrite_node(expr, make_comma_node(code.all, result));
  return TRUE;
}

/* a cast from or to an integer complex type: lowered, 1 */
static a_boolean nfcxx_cint_lower_cast(an_expr_node_ptr expr) {
  an_expr_node_ptr src = expr->variant.operation.operands, result;
  a_type_ptr from = skip_typerefs(src->type), to = skip_typerefs(expr->type);
  nfcxx_ci_code code = {NULL, NULL, NULL}, *c = &code;
  if (is_void_type(to) || (!nfcxx_ci_is(from) && !nfcxx_ci_is(to))) return FALSE;
  if (is_complex_type(to)) {
    a_variable_ptr v = is_complex_type(from) ? nfcxx_ci_save(c, src, from) : NULL, r = make_local_temporary(to);
    nfcxx_ci_set(c, r, 0, v != NULL ? nfcxx_ci_get(v, 0) : src);
    nfcxx_ci_set(c, r, 1, v != NULL ? nfcxx_ci_get(v, 1) : node_for_integer_constant(0L, (an_integer_kind)ik_int));
    result = var_rvalue_expr(r);
  } else {
    a_variable_ptr v = nfcxx_ci_save(c, src, from);
    result = add_cast_if_necessary(nfcxx_ci_get(v, 0), to);
  }
  overwrite_node(expr, make_comma_node(code.all, result));
  return TRUE;
}

/* the parts of a lowered constant */
static void nfcxx_cint_constant_parts(int fk, a_constant_ptr whole, a_constant_ptr real, a_constant_ptr imag) {
  an_internal_complex_value v = *whole->variant.complex_value;
  if (!is_cint_kind(fk)) return;
  nfcxx_cint_constant(fk, &v.real, real);
  nfcxx_cint_constant(fk, &v.imag, imag);
}
