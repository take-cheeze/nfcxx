/* nfcast's SQLite bytecode machine: the C side (nfcast_sqlvm_shim.h; docs/notes/ast.md, "SQLite bytecode").
 *
 * This file IS SQLite: it includes the amalgamation that scripts/setup-sqlvm.sh generates (sqlite3.c with nfcsqExec1 added), so
 * the functions below see SQLite's internals (Vdbe, Mem, the static helpers of vdbe.c). A program links this object instead of
 * another copy of SQLite. */
#include "nfcast_sqlvm_shim.h"
#include "sqlite3_sqlvm.c"

#if SQLITE_JUMPIFNULL != NFCSQ_JUMPIFNULL || SQLITE_NULLEQ != NFCSQ_NULLEQ
#error "nfcast_sqlvm_shim.h: the comparison flags do not match SQLite's"
#endif

/* ---- the program ------------------------------------------------------------------------------------------------------------ */

static void rd(nfcsq_op *o, int lo, int hi) {
  if (o->nr < 0 || hi < lo) return;
  if (o->nr == 3) { o->nr = -1; return; }
  o->r_lo[o->nr] = lo; o->r_hi[o->nr] = hi; ++o->nr;
}
static void wr(nfcsq_op *o, int lo, int hi) {
  if (o->nw < 0 || hi < lo) return;
  if (o->nw == 3) { o->nw = -1; return; }
  o->w_lo[o->nw] = lo; o->w_hi[o->nw] = hi; ++o->nw;
}
static void all(nfcsq_op *o) { o->nr = -1; o->nw = -1; }

/* Is COLL (P4 of a comparison) the BINARY collation, or none: then two texts compare as memcmp and then length. */
static int binary_coll(const VdbeOp *op) {
  if (op->p4type != P4_COLLSEQ || op->p4.pColl == 0) return 1;
  return sqlite3StrICmp(op->p4.pColl->zName, "BINARY") == 0;
}

/* Fills in O for the instruction OP of P: the kind the C++ side runs, and the registers SQLite reads and writes when it runs it.
 * Every opcode that is not listed reads and writes every register as far as the C++ side knows (all), which is always right, only
 * slower. Returns 0, or 1 when the machine refuses the instruction. */
static int describe(Vdbe *p, int pc, nfcsq_op *o) {
  VdbeOp *op = &p->aOp[pc];
  int k = NFCSQ_K_GENERIC;
  memset(o, 0, sizeof(*o));
  o->opcode = op->opcode;
  o->p1 = op->p1; o->p2 = op->p2; o->p3 = op->p3; o->p5 = op->p5;
  o->name = sqlite3OpcodeName(op->opcode);
  switch (op->opcode) {
    /* ---- control flow ---- */
    case OP_Goto: k = NFCSQ_K_GOTO; break;
    case OP_Gosub: k = NFCSQ_K_GOSUB; wr(o, op->p1, op->p1); break;
    case OP_Return: k = NFCSQ_K_RETURN; rd(o, op->p1, op->p1); break;
    case OP_InitCoroutine: k = NFCSQ_K_INITCO; wr(o, op->p1, op->p1); break;
    case OP_EndCoroutine: k = NFCSQ_K_ENDCO; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_Yield: k = NFCSQ_K_YIELD; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_Init: case OP_Once: case OP_Noop: case OP_Explain: case OP_Halt:
      if (op->opcode == OP_Halt && op->p3 > 0) rd(o, op->p3, op->p3);
      break;
    case OP_HaltIfNull: rd(o, op->p3, op->p3); break;
    /* OP_Program (a trigger or a foreign key action): the sub-program runs to its end in nfcsq_step1. It reads the registers
     * of the program through OP_Param, and its frame is restored on return; nothing is known about which: every register. */
    case OP_Program: all(o); break;
    /* instructions on cursors, counters and the schema that touch at most the registers named here (an instruction with no case
     * reads and writes every register, which costs a write-back of every dirty register and a reload of every register) */
    case OP_Delete: if (op->p3 > 0) rd(o, op->p3, op->p3); break;   /* P3: the rowid, for the pre-update hook */
    case OP_RowCell: if (op->p3 > 0) rd(o, op->p3, op->p3); break;
    case OP_FkCounter: case OP_FkIfZero: case OP_ResetCount: case OP_Expire: case OP_SetCookie: break;
    case OP_Offset: case OP_VColumn: wr(o, op->p3, op->p3); break;
    case OP_ReadCookie: wr(o, op->p3, op->p3); break;
    case OP_Pagecount: case OP_MaxPgcnt: wr(o, op->p2, op->p2); break;
    case OP_RowSetAdd: rd(o, op->p1, op->p1); rd(o, op->p2, op->p2); wr(o, op->p1, op->p1); break;
    case OP_RowSetRead: rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); wr(o, op->p3, op->p3); break;
    case OP_RowSetTest: rd(o, op->p1, op->p1); rd(o, op->p3, op->p3); wr(o, op->p1, op->p1); break;
    case OP_GetSubtype: rd(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_SetSubtype: rd(o, op->p1, op->p1); rd(o, op->p2, op->p2); wr(o, op->p2, op->p2); break;
    case OP_ClrSubtype: rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    /* ---- constants and moves ---- */
    case OP_Integer: k = NFCSQ_K_INTEGER; wr(o, op->p2, op->p2); break;
    case OP_Int64: k = NFCSQ_K_INT64; o->i64 = INT32_TO_64(op->p1, op->p3); wr(o, op->p2, op->p2); break;
    case OP_Real: {
      u64 ii = (u64)INT32_TO_64(op->p1, op->p3);
      swapMixedEndianFloat(ii);
      k = NFCSQ_K_REAL; memcpy(&o->i64, &ii, 8); wr(o, op->p2, op->p2);
      break;
    }
    case OP_String8: case OP_String:
      o->z = op->p4.z;
      o->zn = op->opcode == OP_String ? op->p1 : sqlite3Strlen30(op->p4.z);
      if (op->p3 > 0) { rd(o, op->p3, op->p3); } else k = NFCSQ_K_STRING;  /* P3: the LIKE blob test, left to SQLite */
      wr(o, op->p2, op->p2);
      break;
    case OP_Null: case OP_BeginSubrtn:
      k = NFCSQ_K_NULL;
      wr(o, op->p2, op->p3 > op->p2 ? op->p3 : op->p2);
      break;
    case OP_SoftNull: rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_Blob: wr(o, op->p2, op->p2); break;
    case OP_Variable: k = NFCSQ_K_VARIABLE; wr(o, op->p2, op->p2); break;
    case OP_Move: k = NFCSQ_K_MOVE; rd(o, op->p1, op->p1 + op->p3 - 1); wr(o, op->p1, op->p1 + op->p3 - 1); wr(o, op->p2, op->p2 + op->p3 - 1); break;
    case OP_Copy: k = NFCSQ_K_COPY; rd(o, op->p1, op->p1 + op->p3); wr(o, op->p2, op->p2 + op->p3); break;
    case OP_SCopy: k = NFCSQ_K_SCOPY; rd(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_IntCopy: k = NFCSQ_K_INTCOPY; rd(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_ResultRow: k = NFCSQ_K_RESULTROW; rd(o, op->p1, op->p1 + op->p2 - 1); break;
    /* ---- arithmetic, logic, comparisons ---- */
    case OP_Concat: k = NFCSQ_K_CONCAT; goto binop;
    case OP_Add: k = NFCSQ_K_ADD; goto binop;
    case OP_Subtract: k = NFCSQ_K_SUB; goto binop;
    case OP_Multiply: k = NFCSQ_K_MUL; goto binop;
    case OP_Divide: k = NFCSQ_K_DIV; goto binop;
    case OP_Remainder: k = NFCSQ_K_REM; goto binop;
    case OP_BitAnd: k = NFCSQ_K_BITAND; goto binop;
    case OP_BitOr: k = NFCSQ_K_BITOR; goto binop;
    case OP_ShiftLeft: k = NFCSQ_K_SHL; goto binop;
    case OP_ShiftRight: k = NFCSQ_K_SHR; goto binop;
    case OP_And: k = NFCSQ_K_AND; goto binop;
    case OP_Or: k = NFCSQ_K_OR; goto binop;
    binop:
      /* Concat may convert its operands in place (a number to text), and so may the arithmetic (numericType): reread them. */
      rd(o, op->p1, op->p1); rd(o, op->p2, op->p2); wr(o, op->p3, op->p3); wr(o, op->p1, op->p1); wr(o, op->p2, op->p2);
      break;
    case OP_BitNot: k = NFCSQ_K_BITNOT; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_Not: k = NFCSQ_K_NOT; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_IsTrue: k = NFCSQ_K_ISTRUE; o->i64 = op->p4.i; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_AddImm: k = NFCSQ_K_ADDIMM; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_MustBeInt: k = NFCSQ_K_MUSTBEINT; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_RealAffinity: k = NFCSQ_K_REALAFF; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_Cast: rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_Eq: k = NFCSQ_K_EQ; goto cmp;
    case OP_Ne: k = NFCSQ_K_NE; goto cmp;
    case OP_Lt: k = NFCSQ_K_LT; goto cmp;
    case OP_Le: k = NFCSQ_K_LE; goto cmp;
    case OP_Gt: k = NFCSQ_K_GT; goto cmp;
    case OP_Ge: k = NFCSQ_K_GE; goto cmp;
    cmp:
      /* SQLite restores the type flags of the operands after it compared them, but a conversion may leave another representation
       * in them (the number of a text): reread them, to be safe. */
      o->text_cmp = binary_coll(op) && (op->p5 & SQLITE_AFF_MASK) < SQLITE_AFF_NUMERIC;
      rd(o, op->p1, op->p1); rd(o, op->p3, op->p3); wr(o, op->p1, op->p1); wr(o, op->p3, op->p3);
      break;
    case OP_ElseEq: k = NFCSQ_K_ELSEEQ; break;
    case OP_Jump: k = NFCSQ_K_JUMP; break;
    case OP_Permutation: k = NFCSQ_K_NOOP; break;
    case OP_Compare: o->nr = -1; break;  /* the registers come through a permutation; it writes none */
    case OP_If: k = NFCSQ_K_IF; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_IfNot: k = NFCSQ_K_IFNOT; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_IsNull: k = NFCSQ_K_ISNULL; rd(o, op->p1, op->p1); break;
    case OP_NotNull: k = NFCSQ_K_NOTNULL; rd(o, op->p1, op->p1); break;
    case OP_ZeroOrNull: k = NFCSQ_K_ZEROORNULL; rd(o, op->p1, op->p1); rd(o, op->p3, op->p3); wr(o, op->p2, op->p2); break;
    case OP_IsType: if (op->p1 < 0) rd(o, op->p3, op->p3); break;
    case OP_IfPos: k = NFCSQ_K_IFPOS; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_IfNotZero: k = NFCSQ_K_IFNOTZERO; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_DecrJumpZero: k = NFCSQ_K_DECRJZ; rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); break;
    case OP_OffsetLimit: rd(o, op->p1, op->p1); rd(o, op->p3, op->p3); wr(o, op->p2, op->p2); break;
    case OP_MemMax: rd(o, op->p1, op->p2 > op->p1 ? op->p2 : op->p1); rd(o, op->p2, op->p2);
      wr(o, op->p1, op->p1); wr(o, op->p2, op->p2); break;
    case OP_CollSeq: if (op->p1) wr(o, op->p1, op->p1); break;
    /* ---- cursors ---- */
    case OP_Transaction: case OP_TableLock: case OP_Close: case OP_ColumnsUsed: case OP_CursorHint: case OP_NullRow:
    case OP_Rewind: case OP_Last: case OP_Next: case OP_Prev: case OP_SeekEnd: case OP_FinishSeek: case OP_DeferredSeek:
    case OP_SeekHit: case OP_IfEmpty: case OP_SorterSort: case OP_Sort: case OP_SorterNext: case OP_ResetSorter:
    case OP_OpenEphemeral: case OP_OpenAutoindex: case OP_SorterOpen: case OP_OpenDup: case OP_SequenceTest:
    case OP_IfSizeBetween: case OP_Abortable: case OP_ReleaseReg: case OP_CursorLock: case OP_CursorUnlock:
      break;
    case OP_OpenRead: case OP_OpenWrite: case OP_ReopenIdx:
      if (op->p5 & OPFLAG_P2ISREG) { rd(o, op->p2, op->p2); wr(o, op->p2, op->p2); }
      break;
    case OP_OpenPseudo: break;  /* the register it names is read by OP_Column (see below) */
    case OP_Column: wr(o, op->p3, op->p3); break;
    case OP_IfNullRow: wr(o, op->p3, op->p3); break;
    case OP_Rowid: case OP_IdxRowid: case OP_Count: case OP_Sequence: case OP_SorterData: case OP_RowData:
      wr(o, op->p2, op->p2);
      break;
    case OP_NewRowid: wr(o, op->p2, op->p2); if (op->p3) { rd(o, op->p3, op->p3); wr(o, op->p3, op->p3); } break;
    case OP_SeekRowid: case OP_NotExists: rd(o, op->p3, op->p3); wr(o, op->p3, op->p3); break;
    case OP_SeekGE: case OP_SeekGT: case OP_SeekLE: case OP_SeekLT: case OP_Found: case OP_NotFound: case OP_NoConflict:
    case OP_IfNoHope: case OP_IdxGE: case OP_IdxGT: case OP_IdxLE: case OP_IdxLT: case OP_FilterAdd: case OP_Filter: {
      int n = op->p4type == P4_INT32 && op->p4.i > 0 ? op->p4.i : 1;
      rd(o, op->p3, op->p3 + n - 1); wr(o, op->p3, op->p3 + n - 1);  /* the key may be converted in place (affinity) */
      if (op->opcode == OP_FilterAdd || op->opcode == OP_Filter) { rd(o, op->p1, op->p1); wr(o, op->p1, op->p1); }
      break;
    }
    case OP_SeekScan:
      if (pc + 1 < p->nOp) {
        VdbeOp *nx = &p->aOp[pc + 1];
        int n = nx->p4type == P4_INT32 && nx->p4.i > 0 ? nx->p4.i : 1;
        rd(o, nx->p3, nx->p3 + n - 1); wr(o, nx->p3, nx->p3 + n - 1);
      } else all(o);
      break;
    case OP_MakeRecord:  /* applies the affinity to its operands in place */
      rd(o, op->p1, op->p1 + op->p2 - 1); wr(o, op->p1, op->p1 + op->p2 - 1); wr(o, op->p3, op->p3);
      break;
    case OP_Affinity: case OP_TypeCheck: rd(o, op->p1, op->p1 + op->p2 - 1); wr(o, op->p1, op->p1 + op->p2 - 1); break;
    case OP_Insert: rd(o, op->p2, op->p2); rd(o, op->p3, op->p3); break;
    case OP_IdxInsert: case OP_SorterInsert: rd(o, op->p2, op->p2); break;
    case OP_IdxDelete:  /* P5 registers of key; P3, when set, a record to insert, which it may set to NULL */
      rd(o, op->p2, op->p2 + op->p5 - 1);
      if (op->p3 > 0) { rd(o, op->p3, op->p3); wr(o, op->p3, op->p3); }
      break;
    case OP_SorterCompare: rd(o, op->p3, op->p3); break;
    /* ---- functions ---- */
    case OP_Function: case OP_PureFunc: {
      sqlite3_context *ctx = op->p4.pCtx;
      o->argc = ctx->argc;
      rd(o, op->p2, op->p2 + ctx->argc - 1); wr(o, op->p3, op->p3);
      /* A function may change its arguments' representation (sqlite3_value_text of a number): reread them. */
      wr(o, op->p2, op->p2 + ctx->argc - 1);
      o->fn = (void *)ctx->pFunc->xSFunc;
      o->fn_data = ctx->pFunc->pUserData;
      if (op->opcode == OP_Function) k = NFCSQ_K_FUNCTION;
      break;
    }
    case OP_AggStep: case OP_AggStep1: case OP_AggInverse:
      rd(o, op->p2, op->p2 + op->p5 - 1); wr(o, op->p2, op->p2 + op->p5 - 1); rd(o, op->p3, op->p3); wr(o, op->p3, op->p3);
      /* min() and max() set the register of the OP_CollSeq before them when they skip a row (pCtx->skipFlag). */
      if (pc > 0 && p->aOp[pc - 1].opcode == OP_CollSeq && p->aOp[pc - 1].p1) wr(o, p->aOp[pc - 1].p1, p->aOp[pc - 1].p1);
      break;
    case OP_AggFinal: case OP_AggValue:
      rd(o, op->p1, op->p1); wr(o, op->p1, op->p1);
      if (op->p3) wr(o, op->p3, op->p3);
      break;
    default:
      all(o);
      break;
  }
  o->kind = k;
  return 0;
}

int nfcsq_prog(sqlite3_stmt *st, nfcsq_op **ops, int *nop, int *nmem, int *nvar, const char **refuse) {
  Vdbe *p = (Vdbe *)st;
  int i, j, npseudo = 0, *pseudo = 0;
  nfcsq_op *o;
  *ops = 0;
  *refuse = 0;
  if (p->explain) { *refuse = "an EXPLAIN statement"; return SQLITE_ERROR; }
  if (ENC(p->db) != SQLITE_UTF8) { *refuse = "a database whose text encoding is not UTF-8"; return SQLITE_ERROR; }
  o = (nfcsq_op *)sqlite3_malloc64(sizeof(nfcsq_op) * (sqlite3_uint64)(p->nOp > 0 ? p->nOp : 1));
  if (!o) { *refuse = "out of memory"; return SQLITE_NOMEM; }
  for (i = 0; i < p->nOp; ++i) {
    if (describe(p, i, &o[i])) {
      *refuse = sqlite3OpcodeName(p->aOp[i].opcode);
      sqlite3_free(o);
      return SQLITE_ERROR;
    }
    if (p->aOp[i].opcode == OP_OpenPseudo) ++npseudo;
  }
  /* OP_Column on a pseudo-cursor reads the record from the register that OP_OpenPseudo named. */
  if (npseudo) {
    pseudo = (int *)sqlite3_malloc64(sizeof(int) * (sqlite3_uint64)npseudo);
    if (!pseudo) { sqlite3_free(o); *refuse = "out of memory"; return SQLITE_NOMEM; }
    for (i = 0, j = 0; i < p->nOp; ++i)
      if (p->aOp[i].opcode == OP_OpenPseudo) pseudo[j++] = p->aOp[i].p2;
    for (i = 0; i < p->nOp; ++i)
      if (p->aOp[i].opcode == OP_Column)
        for (j = 0; j < npseudo; ++j) rd(&o[i], pseudo[j], pseudo[j]);
    sqlite3_free(pseudo);
  }
  *ops = o;
  *nop = p->nOp;
  *nmem = p->nMem;
  *nvar = p->nVar;
  return SQLITE_OK;
}

void nfcsq_prog_free(nfcsq_op *ops) { sqlite3_free(ops); }

/* ---- a run ------------------------------------------------------------------------------------------------------------------ */

int nfcsq_begin(sqlite3_stmt *st) {
  Vdbe *p = (Vdbe *)st;
  sqlite3 *db = p->db;
  sqlite3_mutex_enter(db->mutex);
  if (p->eVdbeState == VDBE_HALT_STATE) sqlite3_reset(st);
  if (p->eVdbeState == VDBE_RUN_STATE) {
    sqlite3_mutex_leave(db->mutex);
    return SQLITE_MISUSE;
  }
  /* sqlite3Step for a statement in VDBE_READY_STATE. */
  if (p->expired) {
    p->rc = SQLITE_SCHEMA;
    sqlite3_mutex_leave(db->mutex);
    return SQLITE_SCHEMA;
  }
  if (db->nVdbeActive == 0) AtomicStore(&db->u1.isInterrupted, 0);
#ifndef SQLITE_OMIT_TRACE
  if ((db->mTrace & (SQLITE_TRACE_PROFILE | SQLITE_TRACE_XPROFILE)) != 0 && !db->init.busy && p->zSql) {
    sqlite3OsCurrentTimeInt64(db->pVfs, &p->startTime);
  }
#endif
  db->nVdbeActive++;
  if (p->readOnly == 0) db->nVdbeWrite++;
  if (p->bIsReader) db->nVdbeRead++;
  p->pc = 0;
  p->eVdbeState = VDBE_RUN_STATE;
  return SQLITE_OK;
}

int nfcsq_step1(sqlite3_stmt *st, struct nfcsq_carry *carry, int pc, int *next) {
  Vdbe *p = (Vdbe *)st;
  int rc;
  /* OP_Program enters a sub-program (p->aOp and p->aMem become the frame's): nfcsqExec1 runs it to its OP_Halt, which restores this
   * frame, before it returns. Nested triggers nest frames. */
  carry->frame0 = p->pFrame;
  carry->sub_prev = 0;
  p->pc = pc;
  p->db->nVdbeExec++;
  rc = nfcsqExec1(p, carry);
  p->db->nVdbeExec--;
  *next = p->pc;
  return rc;
}

int nfcsq_halt0(sqlite3_stmt *st) {
  Vdbe *p = (Vdbe *)st;
  int rc;
  p->rc = SQLITE_OK;
  p->errorAction = OE_Abort;
  rc = sqlite3VdbeHalt(p);
  if (rc == SQLITE_BUSY) {
    p->rc = SQLITE_BUSY;
    return SQLITE_ERROR;
  }
  return p->rc ? SQLITE_ERROR : SQLITE_DONE;
}

void nfcsq_fail(sqlite3_stmt *st, int rc, const char *msg) {
  Vdbe *p = (Vdbe *)st;
  sqlite3 *db = p->db;
  /* abort_due_to_error of sqlite3VdbeExec */
  if (p->zErrMsg == 0 || msg) sqlite3VdbeError(p, "%s", msg ? msg : sqlite3ErrStr(rc));
  p->rc = rc;
  sqlite3SystemError(db, rc);
  if (p->eVdbeState == VDBE_RUN_STATE) sqlite3VdbeHalt(p);
}

int nfcsq_end(sqlite3_stmt *st, int rc) {
  Vdbe *p = (Vdbe *)st;
  sqlite3 *db = p->db;
  int rrc;
  /* The tail of sqlite3Step. */
  checkProfileCallback(db, p);
  p->pResultRow = 0;
  if (rc == SQLITE_DONE && db->autoCommit) {
    p->rc = doWalCallbacks(db);
    if (p->rc != SQLITE_OK) rc = SQLITE_ERROR;
  } else if (rc != SQLITE_DONE && (p->prepFlags & SQLITE_PREPARE_SAVESQL) != 0) {
    rc = sqlite3VdbeTransferError(p);
  }
  db->errCode = rc;
  (void)sqlite3ApiExit(p->db, p->rc);
  rrc = sqlite3_reset(st);
  sqlite3_mutex_leave(db->mutex);
  return rrc;
}

int nfcsq_rc(sqlite3_stmt *st) { return ((Vdbe *)st)->rc; }

const char *nfcsq_errmsg(sqlite3_stmt *st) {
  Vdbe *p = (Vdbe *)st;
  if (p->zErrMsg) return p->zErrMsg;
  return sqlite3_errmsg(p->db);
}

int nfcsq_reprepare(sqlite3_stmt *st) {
  Vdbe *p = (Vdbe *)st;
  int rc;
  sqlite3_mutex_enter(p->db->mutex);
  rc = sqlite3Reprepare(p);
  if (rc == SQLITE_OK) {
    sqlite3_reset(st);
    p->minWriteFileFormat = 254;  /* as sqlite3_step: the trace callback has seen the statement (tag-20220401a) */
  }
  sqlite3_mutex_leave(p->db->mutex);
  return rc;
}

int nfcsq_interrupted(sqlite3_stmt *st) { return AtomicLoad(&((Vdbe *)st)->db->u1.isInterrupted) != 0; }

/* ---- registers -------------------------------------------------------------------------------------------------------------- */

static void plain(Mem *m, nfcsq_val *out) {
  out->i = 0; out->r = 0; out->z = 0; out->n = 0;
  switch (sqlite3_value_type((sqlite3_value *)m)) {
    case SQLITE_INTEGER: out->type = NFCSQ_INT; out->i = sqlite3_value_int64((sqlite3_value *)m); break;
    case SQLITE_FLOAT: out->type = NFCSQ_REAL; out->r = sqlite3_value_double((sqlite3_value *)m); break;
    case SQLITE_TEXT:
      out->type = NFCSQ_TEXT;
      out->z = (const char *)sqlite3_value_text((sqlite3_value *)m);
      out->n = sqlite3_value_bytes((sqlite3_value *)m);
      if (!out->z) out->type = NFCSQ_NULL;  /* out of memory */
      break;
    case SQLITE_BLOB:
      out->type = NFCSQ_BLOB;
      out->z = (const char *)sqlite3_value_blob((sqlite3_value *)m);
      out->n = sqlite3_value_bytes((sqlite3_value *)m);
      if (!out->z) out->z = "";
      break;
    default: out->type = NFCSQ_NULL; break;
  }
}

void nfcsq_get(sqlite3_stmt *st, int reg, nfcsq_val *out) {
  Mem *m = &((Vdbe *)st)->aMem[reg];
  u16 f = m->flags;
  out->i = 0; out->r = 0; out->z = 0; out->n = 0;
  if ((f & (MEM_Agg | MEM_Subtype | MEM_Zero | MEM_IntReal)) != 0 || (f & MEM_AffMask) == 0 ||
      ((f & MEM_Dyn) != 0 && (m->xDel == sqlite3RowSetDelete || m->xDel == sqlite3VdbeFrameMemDel))) {
    out->type = (f & MEM_Null) && !(f & (MEM_Subtype | MEM_Agg)) ? ((f & MEM_Cleared) ? NFCSQ_CLEARED : NFCSQ_NULL) : NFCSQ_EXOTIC;
    return;
  }
  if (f & MEM_Null) { out->type = (f & MEM_Cleared) ? NFCSQ_CLEARED : NFCSQ_NULL; return; }
  if ((f & MEM_Str) && !(f & (MEM_Int | MEM_Real)) && m->enc != SQLITE_UTF8) { out->type = NFCSQ_EXOTIC; return; }
  plain(m, out);  /* the type sqlite3_value_type gives */
}

void nfcsq_get_result(sqlite3_stmt *st, int reg, nfcsq_val *out) { plain(&((Vdbe *)st)->aMem[reg], out); }

/* ---- the bytes of a count build (docs/notes/ast.md, "The SQL machine") -------------------------------------------------------- */

/* A value's size: its length (text, blob) or 8 (a number), and 0 for NULL. */
static u64 value_size(const Mem *m) {
  u16 f = m->flags;
  if (f & MEM_Null) return 0;
  if (f & (MEM_Str | MEM_Blob)) return (u64)m->n + ((f & MEM_Zero) ? (u64)m->u.nZero : 0);
  return (f & (MEM_Int | MEM_Real | MEM_IntReal)) ? 8 : 0;
}

static u64 values_size(const Mem *m, int n) {
  u64 s = 0;
  int i;
  for (i = 0; i < n; ++i) s += value_size(&m[i]);
  return s;
}

/* The argument bytes the built-in function F is known to read whole; 0 for every other function (one that may stop early or never
 * look, and one the application registered). */
static u64 function_reads(const FuncDef *f, const Mem *a, int n) {
  const char *z = f->zName;
  int i;
  if (!(f->funcFlags & SQLITE_FUNC_BUILTIN) || n < 1) return 0;
  if (!strcmp(z, "upper") || !strcmp(z, "lower") || !strcmp(z, "hex") || !strcmp(z, "quote") || !strcmp(z, "concat") ||
      !strcmp(z, "sum") || !strcmp(z, "total") || !strcmp(z, "avg"))
    return values_size(a, n);
  if (!strcmp(z, "group_concat") || !strcmp(z, "string_agg")) return value_size(a);  /* not the separator */
  if (!strcmp(z, "concat_ws")) return (a->flags & MEM_Null) ? 0 : values_size(a + 1, n - 1);
  if (!strcmp(z, "replace")) {  /* the subject; a NULL argument reads nothing */
    for (i = 0; i < n; ++i)
      if (a[i].flags & MEM_Null) return 0;
    return value_size(a);
  }
  if (!strcmp(z, "length")) return (a->flags & MEM_Str) ? value_size(a) : 0;  /* characters are counted; a blob's size is known */
  return 0;
}

static void count_op(Vdbe *p, const VdbeOp *op, int after, u64 *lb, u64 *sb) {
  Mem *r = p->aMem;
  if (after) {
    switch (op->opcode) {
      /* OPFLAG_TYPEOFARG (with OPFLAG_LENGTHARG, octet_length): only the type or the byte count is wanted, not the content */
      case OP_Column: if (!(op->p5 & OPFLAG_TYPEOFARG)) *lb += value_size(&r[op->p3]); break;
      case OP_RowData: case OP_SorterData: case OP_Rowid: case OP_IdxRowid: *lb += value_size(&r[op->p2]); break;
      case OP_Insert: *sb += value_size(&r[op->p2]) + value_size(&r[op->p3]); break;  /* the record and the rowid */
      case OP_IdxInsert: case OP_SorterInsert: *sb += value_size(&r[op->p2]); break;
      default: break;
    }
    return;
  }
  switch (op->opcode) {
    case OP_SeekRowid: case OP_NotExists: case OP_SorterCompare: *lb += value_size(&r[op->p3]); break;
    case OP_SeekGE: case OP_SeekGT: case OP_SeekLE: case OP_SeekLT: case OP_IdxGE: case OP_IdxGT: case OP_IdxLE: case OP_IdxLT:
      *lb += values_size(&r[op->p3], op->p4.i);
      break;
    case OP_IfNoHope:  /* does not search when an earlier row matched this far */
      if (p->apCsr[op->p1]->seekHit >= op->p4.i) break;
      /* fall through */
    case OP_Found: case OP_NotFound: case OP_NoConflict:  /* P4 0: the key is a record */
      *lb += op->p4.i > 0 ? values_size(&r[op->p3], op->p4.i) : value_size(&r[op->p3]);
      break;
    case OP_IdxDelete: *lb += values_size(&r[op->p2], op->p5); break;  /* the key of the entry to remove */
    case OP_Delete: {  /* the row under the cursor: its record, and its rowid in a table that has one */
      VdbeCursor *cur = p->apCsr[op->p1];
      if ((op->p2 & OPFLAG_ISNOOP) || cur->eCurType != CURTYPE_BTREE || cur->uc.pCursor->eState != CURSOR_VALID) break;
      *sb += (u64)sqlite3BtreePayloadSize(cur->uc.pCursor) + (cur->isTable ? 8 : 0);
      break;
    }
    case OP_Function: case OP_PureFunc: {
      sqlite3_context *ctx = op->p4.pCtx;
      *lb += function_reads(ctx->pFunc, &r[op->p2], ctx->argc);
      break;
    }
    case OP_AggStep: case OP_AggStep1: case OP_AggInverse:  /* AggStep turns into AggStep1 and its P4 into a context */
      *lb += function_reads(op->p4type == P4_FUNCCTX ? op->p4.pCtx->pFunc : op->p4.pFunc, &r[op->p2], op->p5);
      break;
    default: break;
  }
}

void nfcsq_count(sqlite3_stmt *st, int pc, int after, struct nfcsq_carry *carry) {
  Vdbe *p = (Vdbe *)st;
  u64 lb = 0, sb = 0;
  count_op(p, &p->aOp[pc], after, &lb, &sb);
  carry->lb += lb;
  carry->sb += sb;
}

/* The next instruction of a sub-program, about to run: what the one before read or wrote (none of those leaves the frame), and
 * what this one is given. */
void nfcsq_count_sub(void *vdbe, const void *op, struct nfcsq_carry *carry) {
  Vdbe *p = (Vdbe *)vdbe;
  u64 lb = 0, sb = 0;
  if (carry->sub_prev) count_op(p, (const VdbeOp *)carry->sub_prev, 1, &lb, &sb);
  count_op(p, (const VdbeOp *)op, 0, &lb, &sb);
  carry->sub_prev = op;
  carry->lb += lb;
  carry->sb += sb;
}

void nfcsq_value(sqlite3_value *v, nfcsq_val *out) { plain((Mem *)v, out); }

void nfcsq_set(sqlite3_stmt *st, int reg, const nfcsq_val *v) {
  Mem *m = &((Vdbe *)st)->aMem[reg];
  switch (v->type) {
    case NFCSQ_INT: sqlite3VdbeMemSetInt64(m, v->i); break;
    case NFCSQ_REAL: sqlite3VdbeMemSetDouble(m, v->r); break;
    case NFCSQ_TEXT: sqlite3VdbeMemSetStr(m, v->z, v->n, SQLITE_UTF8, SQLITE_TRANSIENT); break;
    case NFCSQ_BLOB: sqlite3VdbeMemSetStr(m, v->z, v->n, 0, SQLITE_TRANSIENT); break;
    case NFCSQ_CLEARED: sqlite3VdbeMemSetNull(m); m->flags = MEM_Null | MEM_Cleared; m->n = 0; break;
    default: sqlite3VdbeMemSetNull(m); break;
  }
}
