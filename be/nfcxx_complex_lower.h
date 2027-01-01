/* Part of EDG's lower_c99.c (scripts/setup-pathb.sh): a complex operation with one real operand works on each part, as gcc
   does, instead of on the real one converted to complex, `(r, 0)`, which gives other results for infinities, NaNs and signed
   zeros. The front end has converted the operand: nfcxx_cx_unconvert undoes that before the operands are lowered, for a cast
   the front end made itself and for a constant it folded (marked by change_binary_operand_types: a constant with
   implicit_cast and not explicit_cast_applied). The functions are be/nfcxx_c99_complex.c's. */

enum { nfcxx_cx_mul_r, nfcxx_cx_r_mul, nfcxx_cx_div_r, nfcxx_cx_add_r, nfcxx_cx_r_add, nfcxx_cx_sub_r, nfcxx_cx_r_sub,
       NFCXX_CX_OPS };

#define NFCXX_CX_NAMES(op)                                                                                                   \
  { "__nfcxx_complex_float16_" op, NULL, "__nfcxx_complex_float_" op, "__nfcxx_complex_double_" op,                          \
    "__nfcxx_complex_double_" op, "__nfcxx_complex_long_double_" op, "__nfcxx_complex_long_double_" op,                      \
    "__nfcxx_complex_float80_" op, "__nfcxx_complex_float128_" op, "__nfcxx_complex_bfloat16_" op }
static constexpr a_library_name_array nfcxx_cx_names[NFCXX_CX_OPS] = {
    NFCXX_CX_NAMES("mul_r"), NFCXX_CX_NAMES("r_mul"), NFCXX_CX_NAMES("div_r"), NFCXX_CX_NAMES("add_r"),
    NFCXX_CX_NAMES("r_add"), NFCXX_CX_NAMES("sub_r"), NFCXX_CX_NAMES("r_sub")};

/* The real value that operand e converts, or NULL if e is not an implicit conversion of a real value to a complex type of
   the parts fkind */
static an_expr_node_ptr nfcxx_cx_real_of(an_expr_node_ptr e, a_float_kind fkind) {
  if (!is_complex_type(e->type)) return NULL;
  if (e->kind == (an_expr_node_kind)enk_operation) {
    if (e->variant.operation.kind != (an_expr_operator_kind)eok_cast || !e->compiler_generated) return NULL;
    an_expr_node_ptr src = e->variant.operation.operands;
    if (is_nonreal_floating_type(src->type) || !is_arithmetic_or_enum_type(src->type)) return NULL;
    src->next = NULL;
    return add_cast_if_necessary(src, float_type(fkind));
  }
  if (e->kind != (an_expr_node_kind)enk_constant) return NULL;
  a_constant_ptr con = e->variant.constant.ptr;
  if (con->kind != (a_constant_repr_kind)ck_complex || !con->implicit_cast || con->explicit_cast_applied) return NULL;
  a_constant_ptr part = local_constant();
  clear_constant(part, (a_constant_repr_kind)ck_float);
  part->type = float_type(fkind);
  part->variant.float_value = con->variant.complex_value->real;
  an_expr_node_ptr node = alloc_node_for_constant(part);
  release_local_constant(&part);
  return node;
}

void nfcxx_cx_unconvert(an_expr_node_ptr expr) {
  int op = (int)expr->variant.operation.kind;
  a_boolean assign = op == eok_add_assign || op == eok_subtract_assign || op == eok_multiply_assign || op == eok_divide_assign;
  if (!assign && op != eok_add && op != eok_subtract && op != eok_multiply && op != eok_divide) return;
  /* a compound assignment is rewritten to the plain operation, of its second operand's type */
  a_type_ptr type = skip_typerefs(assign ? expr->variant.operation.operands->next->type : expr->type);
  if (type->kind != (a_type_kind)tk_complex || is_cint_kind(type->variant.float_kind)) return;
  an_expr_node_ptr o1 = expr->variant.operation.operands, o2 = o1->next;
  an_expr_node_ptr r2 = nfcxx_cx_real_of(o2, type->variant.float_kind);
  if (r2 != NULL) {
    o1->next = r2;
  } else if (!assign && op != eok_divide) { /* a real dividend: gcc divides the two complex values */
    an_expr_node_ptr r1 = nfcxx_cx_real_of(o1, type->variant.float_kind);
    if (r1 != NULL) {
      r1->next = o2;
      expr->variant.operation.operands = r1;
    }
  }
}

/* If expr, a complex add, subtract, multiply or divide, has a real operand, lower it and return TRUE */
static a_boolean nfcxx_cx_lower_mixed(an_expr_node_ptr expr) {
  a_type_ptr       type = skip_typerefs(expr->type);
  a_float_kind     fkind = type->variant.float_kind;
  an_expr_node_ptr a = expr->variant.operation.operands, b = a->next;
  /* a lowered complex value is a struct */
  a_boolean        r1 = is_real_floating_type(a->type), r2 = is_real_floating_type(b->type);
  int              op;

  if (!r1 && !r2) return FALSE;
  switch (expr->variant.operation.kind) {
    case eok_add: op = r1 ? nfcxx_cx_r_add : nfcxx_cx_add_r; break;
    case eok_subtract: op = r1 ? nfcxx_cx_r_sub : nfcxx_cx_sub_r; break;
    case eok_multiply: op = r1 ? nfcxx_cx_r_mul : nfcxx_cx_mul_r; break;
    case eok_divide: op = nfcxx_cx_div_r; break;
    default: return FALSE;
  }
  a_type_ptr part = float_type(fkind);
  overwrite_node(expr, make_prototyped_runtime_call(
                           select_name_from_float_kind(fkind, nfcxx_cx_names[op]),
                           select_routine_from_float_kind(nfcxx_cx_routine[op], fkind), type, r1 ? part : type,
                           r2 ? part : type, a));
  return TRUE;
}
