// Remaining expression checks plus the flow-sensitive passes: definite
// initialization, borrow lifetimes, return paths, summaries and main checks.
#include "nova/Sema/Sema.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_map>

namespace nova {

// ---------------------------------------------------------------------------
// Index / slice / array literals / operators / control-flow expressions.
// ---------------------------------------------------------------------------

Expr* Sema::checkIndex(Index* index, bool valueContext) {
  (void)valueContext;
  Expr* object = checkExpr(index->object, false);
  const Type* ot = object->info.type;
  if (!ot) {
    index->object = object;
    index->info.type = bty_.Void;
    index->info.category = Category::Void;
    return index;
  }

  for (Expr*& idx : index->indices) {
    Expr* v = checkExpr(idx, true);
    v = derefToValue(v);
    if (!v->info.type->isInt()) {
      error(diag::TypeMismatch,
            "indices must be int values; convert chars with int(c) (§4.10 [1])", v->span);
    }
    idx = v;
  }

  Expr* objVal = object->info.category == Category::Place ? wrapRead(object) : object;

  if (ot->isFixedArray()) {
    if (index->indices.size() != ot->dims.size()) {
      error(diag::ArrayShape,
            "array has " + std::to_string(ot->dims.size()) + " dimensions but " +
                std::to_string(index->indices.size()) + " indices were given; partial "
                "indexing does not exist (§9.1 [2])",
            index->span);
    }
    Index* out = ctx.make<Index>();
    out->kind = ExprKind::Index;
    out->object = objVal;
    out->indices = index->indices;
    out->span = index->span;
    out->info.type = ot->fixedElem;
    out->info.category = Category::Place;
    out->info.access.mayRead = objVal->info.access.mayRead;
    out->info.access.mayWritePlace = objVal->info.access.mayMutateObject;
    out->info.access.mayMutateObject =
        (ot->fixedElem->isClass() || ot->fixedElem->isString() || ot->fixedElem->isFixedArray()) &&
        out->info.access.mayWritePlace;
    out->info.borrow = factForPlace(out);
    return out;
  }

  if (ot->isArrayParam()) {
    if (!ot->paramElem) {
      error(diag::ArrayShape,
            "bare '&array' parameters only support length(), forwarding and identity "
            "comparison; indexing is forbidden (S-35)",
            index->span);
      out_placeholder:
      Index* out = ctx.make<Index>();
      out->kind = ExprKind::Index;
      out->object = objVal;
      out->indices = index->indices;
      out->span = index->span;
      out->info.type = bty_.Int;
      out->info.category = Category::Place;
      return out;
    }
    if (index->indices.size() != 1) {
      error(diag::ArrayShape,
            "erased-length array parameters are one-dimensional; exactly one index "
            "is required (§9.1 [5])",
            index->span);
    }
    Index* out = ctx.make<Index>();
    out->kind = ExprKind::Index;
    out->object = objVal;
    out->indices = index->indices;
    out->span = index->span;
    out->info.type = ot->paramElem;
    out->info.category = Category::Place;
    out->info.access.mayRead = objVal->info.access.mayRead;
    out->info.access.mayWritePlace = objVal->info.access.mayMutateObject;
    out->info.access.mayMutateObject = out->info.access.mayWritePlace;
    out->info.borrow = factForPlace(out);
    return out;
  }

  if (ot->isString()) {
    if (index->indices.size() != 1) {
      error(diag::TypeMismatch, "string indexing takes exactly one index (§4.10 [1])",
            index->span);
    }
    Index* out = ctx.make<Index>();
    out->kind = ExprKind::Index;
    out->object = objVal;
    out->indices = index->indices;
    out->span = index->span;
    out->info.type = bty_.Char;
    out->info.category = Category::Place;
    out->info.access.mayRead = true;      // bytes are read-only (§3.5 [1])
    out->info.access.mayWritePlace = false;
    out->info.access.mayMutateObject = false;
    out->info.borrow = factForPlace(out);
    return out;
  }

  error(diag::TypeMismatch, "type " + ot->describe() + " cannot be indexed", index->span);
  goto out_placeholder;
}

Expr* Sema::checkStringSlice(StringSlice* slice, bool valueContext) {
  (void)valueContext;
  Expr* object = checkExpr(slice->object, false);
  const Type* ot = object->info.type;
  if (!ot) {
    slice->object = object;
    slice->info.type = bty_.Void;
    slice->info.category = Category::Void;
    return slice;
  }
  if (!ot->isString()) {
    error(diag::TypeMismatch,
          "slice operands are limited to string and &string views (§4.10 [2], S-38); got " +
              ot->describe(),
          slice->span);
  }

  Expr* begin = checkExpr(slice->begin, true);
  begin = derefToValue(begin);
  if (!begin->info.type->isInt()) {
    error(diag::TypeMismatch, "slice bounds must be int", begin->span);
  }
  Expr* end = checkExpr(slice->end, true);
  end = derefToValue(end);
  if (!end->info.type->isInt()) {
    error(diag::TypeMismatch, "slice bounds must be int", end->span);
  }

  Expr* objVal = object->info.category == Category::Place ? wrapRead(object) : object;
  StringSlice* out = ctx.make<StringSlice>();
  out->kind = ExprKind::StringSlice;
  out->object = objVal;
  out->begin = begin;
  out->end = end;
  out->span = slice->span;
  out->info.type = bty_.String;
  out->info.category = Category::Borrow; // read-only view, not a copy (S-38)
  out->info.access.mayRead = true;
  out->info.access.mayWritePlace = false;
  out->info.access.mayMutateObject = false;

  // View fact: depends on the source fact, owner retained (契约 §10.3).
  BorrowFact* srcFact = objVal->info.borrow ? objVal->info.borrow : factForPlace(objVal);
  BorrowFact* view = makeFact(BorrowOrigin::View,
                              srcFact ? srcFact->rootDecl : nullptr,
                              srcFact && srcFact->origin == BorrowOrigin::View
                                  ? srcFact->ownerValue
                                  : objVal,
                              curFunc_ ? curFunc_->functionScope : packageScope_,
                              srcFact ? std::vector<BorrowFact*>{srcFact}
                                      : std::vector<BorrowFact*>{});
  out->info.borrow = view;
  return out;
}

static void arrayLiteralShape(Sema& sema, Expr* e, std::uint32_t depth,
                              std::vector<std::uint64_t>& dims,
                              std::vector<Expr*>& leaves, SourceRange span,
                              int& leafDepth) {
  if (e->kind != ExprKind::ArrayLit) {
    if (leafDepth < 0) {
      leafDepth = static_cast<int>(depth);
    } else if (leafDepth != static_cast<int>(depth)) {
      sema.reportShapeError(e, "array literal nesting is inconsistent (S-41)");
    }
    leaves.push_back(e);
    return;
  }
  ArrayLit* lit = static_cast<ArrayLit*>(e);
  if (dims.size() <= depth) dims.push_back(lit->nested.size());
  else if (dims[depth] != lit->nested.size()) {
    sema.reportShapeError(e, "array literal rows must have identical lengths (S-41)");
  }
  for (Expr* el : lit->nested) {
    arrayLiteralShape(sema, el, depth + 1, dims, leaves, span, leafDepth);
  }
}

Expr* Sema::checkArrayLiteral(ArrayLit* lit, const Type* target) {
  std::vector<std::uint64_t> dims;
  std::vector<Expr*> leaves;
  int leafDepth = -1;

  if (lit->nested.empty()) {
    if (!target || !target->isFixedArray()) {
      error(diag::ArrayShape,
            "empty array literals require a type context (§9.1 [3])", lit->span);
      lit->info.type = target ? target : bty_.Void;
      lit->info.category = Category::Value;
      return lit;
    }
    dims = target->dims;
    lit->info.type = target;
    lit->info.category = Category::Value;
    lit->info.access = {true, false, false};
    return lit;
  }

  arrayLiteralShape(*this, lit, 0, dims, leaves, lit->span, leafDepth);

  if (target && target->isFixedArray()) {
    if (dims != target->dims) {
      error(diag::ArrayShape,
            "array literal shape does not match " + target->describe() + " (§9.1 [3])",
            lit->span);
    }
  }

  // Element typing with a common promoted type (§1.5, §9.1 [3]).
  const Type* elemType = nullptr;
  if (target && target->isFixedArray()) elemType = target->fixedElem;
  std::vector<Expr*> checked;
  for (Expr* leaf : leaves) {
    Expr* v = elemType ? checkExprWithTarget(leaf, elemType, true) : checkExpr(leaf, true);
    v = derefToValue(v);
    checked.push_back(v);
  }
  if (!elemType) {
    for (Expr* v : checked) {
      if (v->info.type->isVoid()) {
        error(diag::VoidInValueContext, "void expressions cannot be array elements", v->span);
        continue;
      }
      if (!elemType) {
        elemType = v->info.type;
        continue;
      }
      const Type* common = commonNumericType(elemType, v->info.type);
      if (common) {
        // Re-insert conversions on previously checked elements.
        for (Expr*& prev : checked) {
          if (prev->info.type != common) {
            prev = insertConversion(prev, common, ConversionOrigin::Implicit);
          }
        }
        elemType = common;
      } else if (v->info.type != elemType) {
        error(diag::TypeMismatch,
              "array literal elements must share one type after promotion: " +
                  elemType->describe() + " vs " + v->info.type->describe() + " (§1.5)",
              v->span);
      }
    }
  }
  if (elemType && (elemType->isFixedArray() || elemType->isArrayParam())) {
    error(diag::ArrayElemType, "array element types must not be arrays (S-41)", lit->span);
  }

  lit->elements = std::move(checked);
  lit->writtenDepth = static_cast<std::uint32_t>(dims.size());
  lit->info.type = pool_.fixedArray(elemType ? elemType : bty_.Int, dims);
  lit->info.category = Category::Value;
  lit->info.access = {true, false, false};
  return lit;
}

void Sema::reportShapeError(Expr* e, const std::string& msg) {
  error(diag::ArrayShape, msg, e->span);
}

Expr* Sema::checkBinary(Binary* b, bool valueContext) {
  (void)valueContext;
  Expr* lhs = checkExpr(b->lhs, false);
  lhs = derefToValue(lhs);
  Expr* rhs = checkExpr(b->rhs, false);
  rhs = derefToValue(rhs);
  if (!lhs->info.type || !rhs->info.type) {
    b->lhs = lhs;
    b->rhs = rhs;
    b->info.type = bty_.Void;
    b->info.category = Category::Void;
    b->info.completion = Completion::MayComplete;
    return b;
  }

  auto reject = [&](std::string why) {
    error(diag::TypeMismatch, std::move(why), b->span);
  };
  auto requireNumeric = [&](Expr* e) -> bool {
    if (e->info.type->isChar()) {
      error(diag::TypeMismatch,
            "char does not participate in arithmetic directly; convert with int(c) "
            "(§3.6 [2], S-03)",
            e->span);
      return false;
    }
    if (!e->info.type->isInt() && !e->info.type->isFloat()) {
      error(diag::TypeMismatch,
            "arithmetic operands must be int or float, got " + e->info.type->describe(),
            e->span);
      return false;
    }
    return true;
  };

  switch (b->op) {
    case BinaryOpK::Add:
    case BinaryOpK::Subtract:
    case BinaryOpK::Multiply:
    case BinaryOpK::Divide: {
      requireNumeric(lhs);
      requireNumeric(rhs);
      const Type* common = commonNumericType(lhs->info.type, rhs->info.type);
      if (common) {
        if (lhs->info.type != common) lhs = insertConversion(lhs, common, ConversionOrigin::Implicit);
        if (rhs->info.type != common) rhs = insertConversion(rhs, common, ConversionOrigin::Implicit);
      }
      b->info.type = lhs->info.type;
      b->info.category = Category::Value;
      break;
    }
    case BinaryOpK::Remainder: {
      requireNumeric(lhs);
      requireNumeric(rhs);
      if (lhs->info.type->isFloat() || rhs->info.type->isFloat()) {
        reject("'%' only accepts int operands (§3.6 [5], S-46)");
      }
      b->info.type = bty_.Int;
      b->info.category = Category::Value;
      break;
    }
    case BinaryOpK::Less:
    case BinaryOpK::Greater:
    case BinaryOpK::LessEqual:
    case BinaryOpK::GreaterEqual: {
      bool lok = lhs->info.type->isInt() || lhs->info.type->isFloat() || lhs->info.type->isChar();
      bool rok = rhs->info.type->isInt() || rhs->info.type->isFloat() || rhs->info.type->isChar();
      if (!lok || !rok) {
        reject("relational operands must be int/float (chars compare by byte value); "
               "strings do not support ordering (§4.4)");
      } else {
        const Type* common = commonNumericType(lhs->info.type, rhs->info.type);
        if (common) {
          if (lhs->info.type != common) {
            lhs = insertConversion(lhs, common, ConversionOrigin::Implicit);
          }
          if (rhs->info.type != common) {
            rhs = insertConversion(rhs, common, ConversionOrigin::Implicit);
          }
        }
      }
      b->info.type = bty_.Bool;
      b->info.category = Category::Value;
      break;
    }
    case BinaryOpK::Equal:
    case BinaryOpK::NotEqual: {
      const Type* lt = lhs->info.type;
      const Type* rt = rhs->info.type;
      bool comparable = false;
      if (lt->isClass() && rt->isClass()) {
        comparable = lt == rt; // identity comparison on the same class (§4.4 [3])
      } else if (lt->isFixedArray() && rt->isFixedArray()) {
        comparable = lt == rt; // identity on same array type (契约 §8.2)
      } else if (lt->isString() && rt->isString()) {
        comparable = true; // content comparison (§3.5 [1])
      } else if ((lt->isBool() && rt->isBool()) || (lt->isChar() && rt->isChar())) {
        comparable = true;
      } else if ((lt->isInt() || lt->isFloat()) && (rt->isInt() || rt->isFloat())) {
        const Type* common = commonNumericType(lt, rt);
        if (common) {
          if (lt != common) lhs = insertConversion(lhs, common, ConversionOrigin::Implicit);
          if (rt != common) rhs = insertConversion(rhs, common, ConversionOrigin::Implicit);
        }
        comparable = true;
      }
      if (!comparable) {
        reject("these types cannot be compared with " +
               std::string(b->op == BinaryOpK::Equal ? "==" : "<>") + " (§4.4)");
      }
      b->info.type = bty_.Bool;
      b->info.category = Category::Value;
      break;
    }
    case BinaryOpK::And:
    case BinaryOpK::Or:
    case BinaryOpK::Xor: {
      if (!lhs->info.type->isBool() || !rhs->info.type->isBool()) {
        reject("logical operands must be bool (§3.6 [6], S-45)");
      }
      b->info.type = bty_.Bool;
      b->info.category = Category::Value;
      break;
    }
  }

  b->lhs = lhs;
  b->rhs = rhs;
  b->info.access = {true, false, false};
  b->info.completion =
      lhs->info.completion == Completion::NoNormalCompletion ||
              rhs->info.completion == Completion::NoNormalCompletion
          ? Completion::NoNormalCompletion
          : Completion::MayComplete;
  return b;
}

Expr* Sema::checkUnary(Unary* u, bool valueContext) {
  (void)valueContext;

  // -2147483648: the literal magnitude 2^31 is only legal under unary minus
  // and is normalized to a negative IntLiteral (S-52, 契约 §7.1).
  if (u->op == UnaryOpK::Negate && u->operand->kind == ExprKind::IntLit) {
    IntLit* lit = static_cast<IntLit*>(u->operand);
    if (lit->raw == 2147483648ull) {
      IntLit* folded = ctx.make<IntLit>();
      folded->kind = ExprKind::IntLit;
      folded->raw = lit->raw;
      folded->value = -2147483648;
      folded->span = u->span;
      folded->negatedOperand = true;
      folded->info.type = bty_.Int;
      folded->info.category = Category::Value;
      folded->info.access = {true, false, false};
      return folded;
    }
  }

  Expr* operand = checkExpr(u->operand, true);
  operand = derefToValue(operand);
  u->operand = operand;
  if (!operand->info.type) {
    u->info.type = bty_.Void;
    u->info.category = Category::Void;
    u->info.completion = Completion::MayComplete;
    return u;
  }

  switch (u->op) {
    case UnaryOpK::Negate:
    case UnaryOpK::Plus: {
      if (operand->info.type->isChar()) {
        error(diag::TypeMismatch,
              "char cannot be negated directly; convert with int(c) (§4.3 [4])", u->span);
      } else if (!operand->info.type->isInt() && !operand->info.type->isFloat()) {
        error(diag::TypeMismatch,
              "unary '" + std::string(u->op == UnaryOpK::Negate ? "-" : "+") +
                  "' requires int or float, got " + operand->info.type->describe(),
              u->span);
      }
      u->info.type = operand->info.type;
      u->info.category = Category::Value;
      break;
    }
    case UnaryOpK::Not: {
      if (!operand->info.type->isBool()) {
        error(diag::TypeMismatch, "'not' requires a bool operand (§3.6 [6])", u->span);
      }
      u->info.type = bty_.Bool;
      u->info.category = Category::Value;
      break;
    }
  }
  u->info.access = {true, false, false};
  u->info.completion = operand->info.completion;
  return u;
}

void Sema::computeBlockCompletion(Block* b) {
  Completion completion = b->tail ? b->tail->info.completion : Completion::MayComplete;
  for (const Stmt* s : b->statements) {
    if (stmtCompletion(s) == Completion::NoNormalCompletion) {
      completion = Completion::NoNormalCompletion;
      break;
    }
  }
  b->info.completion = completion;
}

Completion Sema::stmtCompletion(const Stmt* s) {
  switch (s->kind) {
    case StmtKind::ExprStmt: {
      const Expr* e = static_cast<const ExprStmt*>(s)->expr;
      return e ? e->info.completion : Completion::MayComplete;
    }
    case StmtKind::DeclStmt: return Completion::MayComplete;
    case StmtKind::While: return Completion::MayComplete;
    case StmtKind::ForRange:
    case StmtKind::ForEach: return Completion::MayComplete;
    case StmtKind::Return:
    case StmtKind::Break:
    case StmtKind::Continue: return Completion::NoNormalCompletion;
    // Yield suspends an activation; the statement completes upon resumption.
    case StmtKind::Yield: return static_cast<const YieldStmt*>(s)->value->info.completion;
  }
  return Completion::MayComplete;
}

Expr* Sema::checkBlockExpr(Block* b, bool valueContext) {
  if (!b->scope) {
    b->scope = makeScope(ScopeKind::Block, curScope_, curModule_);
  }
  Scope* saved = curScope_;
  Scope* savedTask = curTaskOwnerScope_;
  curScope_ = b->scope;
  curTaskOwnerScope_ = b->scope;
  checkStmtList(b->statements, b->scope);
  if (b->tail) {
    bool savedNone = noneAllowed_;
    noneAllowed_ = true; // block tail may be `none` (S-48)
    b->tail = checkExpr(b->tail, valueContext);
    noneAllowed_ = savedNone;
  }
  curScope_ = saved;
  curTaskOwnerScope_ = savedTask;

  b->info.type = b->tail ? b->tail->info.type : bty_.Void;
  b->info.category = b->tail
                         ? (b->tail->info.type->isVoid() ? Category::Void : Category::Value)
                         : Category::Void;
  b->info.access = {true, false, false};
  computeBlockCompletion(b);
  return b;
}

Expr* Sema::checkIfExpr(If* e, bool valueContext) {
  Expr* cond = checkExpr(e->condition, false);
  cond = derefToValue(cond);
  if (!cond->info.type) {
    e->condition = cond;
    e->info.type = bty_.Void;
    e->info.category = Category::Void;
    e->info.completion = Completion::MayComplete;
    return e;
  }
  if (!cond->info.type->isBool()) {
    error(diag::TypeMismatch,
          "'if' condition must be bool; no truthiness conversion exists (§5.2 [1])",
          cond->span);
  }
  e->condition = cond;

  checkBlockExpr(e->thenBlock, valueContext);
  const Type* thenType = e->thenBlock->info.type;

  if (e->elseBranch) {
    if (e->elseBranch->kind == ExprKind::Block) {
      checkBlockExpr(static_cast<Block*>(e->elseBranch), valueContext);
    } else if (e->elseBranch->kind == ExprKind::If) {
      checkIfExpr(static_cast<If*>(e->elseBranch), valueContext);
    }
  }

  if (valueContext && !e->elseBranch) {
    error(diag::Syntax, "an 'if' used as an expression requires 'else' (§4.8 [1])", e->span);
  }
  if (valueContext && e->elseBranch) {
    const Type* elseType = e->elseBranch->info.type;
    if (thenType != elseType) {
      error(diag::BranchTypeMismatch,
            "if-expression branches must have exactly the same type: " + thenType->describe() +
                " vs " + elseType->describe() + " (no automatic promotion, §3.6 [3], §4.8 [2])",
            e->span);
    }
  }

  if (valueContext) {
    e->info.type = thenType;
    e->info.category = thenType->isVoid() ? Category::Void : Category::Value;
  } else {
    e->info.type = bty_.Void;
    e->info.category = Category::Void;
  }
  Completion completion = e->thenBlock->info.completion;
  if (e->elseBranch) {
    if (e->elseBranch->info.completion == Completion::NoNormalCompletion &&
        completion == Completion::NoNormalCompletion) {
      completion = Completion::NoNormalCompletion;
    } else {
      completion = Completion::MayComplete;
    }
  } else {
    completion = Completion::MayComplete;
  }
  e->info.completion = completion;
  e->info.access = {true, false, false};
  return e;
}

static bool patternIsPredicate(const Expr* e) {
  // Patterns containing relational, equality or logical operators are
  // predicate patterns (S-34, 契约 §11.3).
  if (!e) return false;
  if (e->kind == ExprKind::Binary) {
    switch (static_cast<const Binary*>(e)->op) {
      case BinaryOpK::Less:
      case BinaryOpK::Greater:
      case BinaryOpK::LessEqual:
      case BinaryOpK::GreaterEqual:
      case BinaryOpK::Equal:
      case BinaryOpK::NotEqual:
      case BinaryOpK::And:
      case BinaryOpK::Or:
      case BinaryOpK::Xor:
        return true;
      default:
        break;
    }
  }
  if (e->kind == ExprKind::Unary && static_cast<const Unary*>(e)->op == UnaryOpK::Not) {
    return true;
  }
  if (e->kind == ExprKind::Read) return patternIsPredicate(static_cast<const Read*>(e)->place);
  if (e->kind == ExprKind::Convert) return patternIsPredicate(static_cast<const Convert*>(e)->operand);
  if (e->kind == ExprKind::Unary) return patternIsPredicate(static_cast<const Unary*>(e)->operand);
  if (e->kind == ExprKind::Binary) {
    return patternIsPredicate(static_cast<const Binary*>(e)->lhs) ||
           patternIsPredicate(static_cast<const Binary*>(e)->rhs);
  }
  return false;
}

Expr* Sema::checkMatchExpr(Match* m, bool valueContext) {
  Expr* subject = checkExpr(m->subject, false);
  subject = derefToValue(subject);
  if (!subject->info.type) {
    m->subject = subject;
    m->info.type = bty_.Void;
    m->info.category = Category::Void;
    m->info.completion = Completion::MayComplete;
    return m;
  }
  if (subject->info.type->isVoid()) {
    error(diag::VoidInValueContext, "match subject cannot be void", subject->span);
  }
  m->subject = subject;

  bool anyPredicate = false;
  bool anyValue = false;
  for (MatchArm& arm : m->arms) {
    bool predicate = patternIsPredicate(arm.pattern);
    arm.isPredicate = predicate;
    anyPredicate |= predicate;
    anyValue |= !predicate;
    bool savedNone = noneAllowed_;
    noneAllowed_ = false;
    if (predicate) {
      Expr* cond = checkExpr(arm.pattern, true);
      cond = derefToValue(cond);
      if (!cond->info.type->isBool()) {
        error(diag::TypeMismatch, "predicate patterns must evaluate to bool (S-34)",
              cond->span);
      }
      arm.pattern = cond;
    } else {
      // Value pattern: implicitly compared with the subject via ==.
      arm.pattern = checkExprWithTarget(arm.pattern, subject->info.type, true);
      arm.pattern = derefToValue(arm.pattern);
    }
    noneAllowed_ = savedNone;
    checkBlockExpr(arm.body, valueContext);
  }
  if (anyPredicate && anyValue) {
    error(diag::Syntax,
          "a match cannot mix predicate and value patterns (§5.3 [1], S-34)", m->span);
  }

  if (m->elseBlock) {
    checkBlockExpr(m->elseBlock, valueContext);
  } else if (valueContext) {
    error(diag::Syntax, "a match used as an expression requires an else branch (§5.3 [2])",
          m->span);
  }

  if (valueContext) {
    const Type* t = nullptr;
    for (const MatchArm& arm : m->arms) {
      if (!t) {
        t = arm.body->info.type;
      } else if (t != arm.body->info.type) {
        error(diag::BranchTypeMismatch,
              "match arms must have exactly the same type in expression context (§4.8 [2])",
              arm.body->span);
      }
    }
    if (m->elseBlock && t && m->elseBlock->info.type != t) {
      error(diag::BranchTypeMismatch, "match else branch type does not match the arms (§4.8 [2])",
            m->elseBlock->span);
    }
    m->info.type = t ? t : bty_.Void;
    m->info.category = m->info.type->isVoid() ? Category::Void : Category::Value;
  } else {
    m->info.type = bty_.Void;
    m->info.category = Category::Void;
  }

  Completion completion = m->elseBlock ? m->elseBlock->info.completion : Completion::MayComplete;
  for (const MatchArm& arm : m->arms) {
    if (arm.body->info.completion == Completion::NoNormalCompletion &&
        completion == Completion::NoNormalCompletion) {
      continue;
    }
    completion = Completion::MayComplete;
    break;
  }
  m->info.completion = completion;
  m->info.access = {true, false, false};
  return m;
}

Expr* Sema::checkAwait(Await* a, bool valueContext) {
  (void)valueContext;
  if (!curFunc_ || curFunc_->execution == ExecutionKind::Sync) {
    error(diag::AsyncRule, "'await' is only valid inside async functions (§12.2 [5])", a->span);
  }
  Expr* task = checkExpr(a->task, true);
  task = derefToValue(task);
  if (!task->info.type || !task->info.type->isTask()) {
    error(diag::TypeMismatch,
          "'await' requires a task handle (async function call result), got " +
              (task->info.type ? task->info.type->describe() : std::string("unknown")),
          a->span);
    a->info.type = bty_.Void;
    a->info.category = Category::Void;
    return a;
  }
  a->task = task;
  a->info.type = task->info.type->taskResult;
  a->info.category = a->info.type->isVoid() ? Category::Void : Category::Value;
  a->info.access = {true, false, a->info.category != Category::Void};
  a->info.completion = task->info.completion;
  return a;
}

// ---------------------------------------------------------------------------
// Pass 7: flow checks.
// ---------------------------------------------------------------------------

namespace {

enum class InitState { Uninit, Init };

struct InitStates {
  std::unordered_map<const VarDecl*, InitState> map;
  InitState get(const VarDecl* v) const {
    auto it = map.find(v);
    return it == map.end() ? InitState::Init : it->second; // params start initialized
  }
  void set(const VarDecl* v, InitState s) { map[v] = s; }
  static InitStates merge(const InitStates& a, const InitStates& b) {
    InitStates out = a;
    for (const auto& [v, s] : b.map) {
      auto it = out.map.find(v);
      if (it == out.map.end()) {
        out.map[v] = s;
      } else if (it->second != s) {
        it->second = InitState::Uninit; // both branches must initialize
      }
    }
    return out;
  }
};

} // namespace

class Sema::FlowVisitor {
public:
  FlowVisitor(Sema& sema, FuncDecl* fn) : sema_(sema), fn_(fn) {
    // Class-type instance fields must be initialized on every normal exit path
    // of every constructor (§6.3 [2]); value fields are zero-initialized.
    if (fn_->decl && fn_->decl->ownerClass) {
      owner_ = fn_->decl->ownerClass;
      for (Decl* m : owner_->members) {
        if (m->kind != Decl::Kind::Var) continue;
        VarDecl* f = m->var;
        if (f->storage != Storage::InstanceField) continue;
        bool needsInit = f->type && (f->type->isClass() || f->type->isString() ||
                                     f->type->isFixedArray());
        if (!needsInit) continue;
        fields_.push_back(f);
      }
    }
  }

  void run(Block* body) {
    InitStates entry;
    for (VarDecl* p : fn_->params) {
      entry.set(p, InitState::Init);
    }
    if (fn_->selfParam) entry.set(fn_->selfParam, InitState::Init);
    // Fields: constructors start with declared initializers only; other
    // functions see fully initialized objects.
    for (VarDecl* f : fields_) {
      bool ctor = fn_->isConstructor;
      bool hasInit = f->initializer != nullptr;
      if (!ctor || hasInit) {
        entry.set(f, InitState::Init);
      } else {
        entry.set(f, InitState::Uninit);
      }
    }
    InitStates exit;
    bool terminated = checkBlock(body, entry, &exit);
    if (!terminated && fn_->isConstructor) {
      verifyFields(exit, body->span);
    }
  }

  // Records writes/reads for function summaries.
  std::set<const VarDecl*> writtenThrough;  // alias params written via targets
  std::set<const VarDecl*> readThrough;     // params read

private:
  Sema& sema_;
  FuncDecl* fn_;
  ClassDecl* owner_ = nullptr;
  std::vector<VarDecl*> fields_; // class-type fields requiring ctor initialization
  std::vector<InitStates> breakStates_;

  void verifyFields(const InitStates& st, SourceRange span) {
    for (VarDecl* f : fields_) {
      if (st.get(f) == InitState::Uninit) {
        sema_.diags.report(
            Severity::Error, diag::MissingInit,
            "class-type field '" + f->decl->name +
                "' is not assigned on every normal exit path of the constructor (§6.3 [2])",
            span);
      }
    }
  }

  void readExpr(Expr* e, InitStates& st) {
    if (!e) return;
    switch (e->kind) {
      case ExprKind::DeclRef: {
        VarDecl* var = static_cast<DeclRef*>(e)->var;
        readThrough.insert(var);
        if (st.get(var) == InitState::Uninit) {
          // Exempt reads that are the base of an initialization write (handled
          // by callers); plain reads here are errors.
          sema_.diags.report(Severity::Error, diag::UseBeforeInit,
                             "variable '" + var->decl->name +
                                 "' may be read before initialization on some path "
                                 "(§6.2 [4])",
                             e->span);
        }
        break;
      }
      case ExprKind::Read: readExpr(static_cast<Read*>(e)->place, st); break;
      case ExprKind::Unary: readExpr(static_cast<Unary*>(e)->operand, st); break;
      case ExprKind::Convert: readExpr(static_cast<Convert*>(e)->operand, st); break;
      case ExprKind::Binary:
        readExpr(static_cast<Binary*>(e)->lhs, st);
        readExpr(static_cast<Binary*>(e)->rhs, st);
        break;
      case ExprKind::Index: {
        Index* i = static_cast<Index*>(e);
        readExpr(i->object, st);
        for (Expr* idx : i->indices) readExpr(idx, st);
        break;
      }
      case ExprKind::StringSlice: {
        StringSlice* s = static_cast<StringSlice*>(e);
        readExpr(s->object, st);
        readExpr(s->begin, st);
        readExpr(s->end, st);
        break;
      }
      case ExprKind::Field: {
        Field* f = static_cast<Field*>(e);
        if (f->decl && f->decl->kind == Decl::Kind::Var) {
          VarDecl* var = f->decl->var;
          readThrough.insert(var);
          if (std::find(fields_.begin(), fields_.end(), var) != fields_.end() &&
              st.get(var) == InitState::Uninit) {
            sema_.diags.report(
                Severity::Error, diag::UseBeforeInit,
                "field '" + var->decl->name +
                    "' is read before the constructor has initialized it on this "
                    "path (§6.3 [2])",
                e->span);
          }
        }
        readExpr(f->object, st);
        break;
      }
      case ExprKind::BindRef: readExpr(static_cast<BindRef*>(e)->place, st); break;
      case ExprKind::MaterializeTemp: readExpr(static_cast<MaterializeTemp*>(e)->value, st); break;
      case ExprKind::ArrayLit:
        for (Expr* el : static_cast<ArrayLit*>(e)->elements) readExpr(el, st);
        break;
      case ExprKind::Block: {
        Block* b = static_cast<Block*>(e);
        InitStates local = st;
        for (const Stmt* s : b->statements) checkStmtRead(s, local);
        if (b->tail) readExpr(b->tail, local);
        break;
      }
      case ExprKind::If: {
        If* i = static_cast<If*>(e);
        readExpr(i->condition, st);
        readExpr(i->thenBlock, st);
        if (i->elseBranch) readExpr(i->elseBranch, st);
        break;
      }
      case ExprKind::Match: {
        Match* m = static_cast<Match*>(e);
        readExpr(m->subject, st);
        for (const MatchArm& arm : m->arms) {
          readExpr(arm.pattern, st);
          readExpr(arm.body, st);
        }
        if (m->elseBlock) readExpr(m->elseBlock, st);
        break;
      }
      case ExprKind::Await: readExpr(static_cast<Await*>(e)->task, st); break;
      case ExprKind::Assign: {
        Assign* a = static_cast<Assign*>(e);
        // Multi-target semantics keep this simple: read target place except a
        // direct variable target (which is being initialized).
        if (a->target->kind != ExprKind::DeclRef) readExpr(a->target, st);
        readExpr(a->value, st);
        break;
      }
      case ExprKind::MultiAssign: {
        MultiAssign* m = static_cast<MultiAssign*>(e);
        for (Expr* t : m->targets) {
          if (t->kind != ExprKind::DeclRef) readExpr(t, st);
        }
        for (Expr* v : m->values) readExpr(v, st);
        break;
      }
      case ExprKind::Call: {
        Call* c = static_cast<Call*>(e);
        const bool receiverIsOutput =
            c->receiver &&
            (c->receiverEffect == ParameterEffectKind::InitializeOnNormalReturn ||
             c->receiverEffect == ParameterEffectKind::InitializeOnTrueReturn);
        if (c->receiver && !receiverIsOutput) readExpr(c->receiver, st);
        for (std::size_t ai = 0; ai < c->args.size(); ++ai) {
          const CallArg& ca = c->args[ai];
          if (!ca.expression) continue;
          // Declared effects stand in during the flow pass; call-site effects
          // are patched afterwards (finalizeSummaries).
          ParameterEffectKind eff =
              ai < c->callee->paramEffects.size() ? c->callee->paramEffects[ai]
                                                  : ca.effect;
          bool isOutput = eff == ParameterEffectKind::InitializeOnNormalReturn ||
                          eff == ParameterEffectKind::InitializeOnTrueReturn;
          if (isOutput && ca.expression->kind == ExprKind::BindRef) {
            // Output parameter: the place is written, not read.
            BindRef* br = static_cast<BindRef*>(ca.expression);
            if (br->place->kind != ExprKind::DeclRef) readExpr(br->place, st);
          } else {
            readExpr(ca.expression, st);
          }
        }
        break;
      }
      case ExprKind::Construct: {
        Construct* c = static_cast<Construct*>(e);
        for (const CallArg& ca : c->args) readExpr(ca.expression, st);
        break;
      }
      default:
        break;
    }
  }

  void checkStmtRead(const Stmt* s, InitStates& st) {
    switch (s->kind) {
      case StmtKind::ExprStmt: readExpr(static_cast<const ExprStmt*>(s)->expr, st); break;
      case StmtKind::DeclStmt: {
        const DeclStmt* ds = static_cast<const DeclStmt*>(s);
        if (ds->decl->kind == Decl::Kind::Var && ds->decl->var->initializer) {
          readExpr(ds->decl->var->initializer, st);
        }
        break;
      }
      case StmtKind::While: {
        const WhileStmt* w = static_cast<const WhileStmt*>(s);
        readExpr(w->condition, st);
        readExpr(w->body, st);
        break;
      }
      case StmtKind::ForRange: {
        const ForRangeStmt* f = static_cast<const ForRangeStmt*>(s);
        readExpr(f->start, st);
        readExpr(f->stop, st);
        readExpr(f->step, st);
        readExpr(f->body, st);
        break;
      }
      case StmtKind::ForEach: {
        const ForEachStmt* f = static_cast<const ForEachStmt*>(s);
        readExpr(f->iterable, st);
        readExpr(f->body, st);
        break;
      }
      case StmtKind::Return: readExpr(static_cast<const ReturnStmt*>(s)->value, st); break;
      case StmtKind::Yield: readExpr(static_cast<const YieldStmt*>(s)->value, st); break;
      default: break;
    }
  }

  // Walks a block with flow-sensitive states; returns true if all paths terminate.
  bool checkBlock(Block* b, InitStates st, InitStates* exitStates) {
    InitStates cur = st;
    bool terminated = false;
    for (const Stmt* s : b->statements) {
      if (terminated) {
        // Unreachable statements are kept for diagnostics only.
        if (sema_.warnDeadCode(s)) {
          sema_.diags.report(Severity::Warning, diag::DeadCode,
                             "statement is unreachable", s->span);
        }
        break;
      }
      terminated = checkStmtFlow(s, cur);
    }
    if (!terminated && b->tail) {
      applyExprFlow(b->tail, cur);
    }
    if (exitStates) *exitStates = cur;
    return terminated;
  }

  bool checkStmtFlow(const Stmt* s, InitStates& st) {
    switch (s->kind) {
      case StmtKind::ExprStmt: {
        const ExprStmt* es = static_cast<const ExprStmt*>(s);
        applyExprFlow(es->expr, st);
        return es->expr && es->expr->info.completion == Completion::NoNormalCompletion;
      }
      case StmtKind::DeclStmt: {
        const DeclStmt* ds = static_cast<const DeclStmt*>(s);
        if (ds->decl->kind != Decl::Kind::Var) return false;
        VarDecl* var = ds->decl->var;
        if (var->initializer) {
          readExpr(var->initializer, st);
          st.set(var, InitState::Init);
        } else if (var->binding == BindingMode::Value) {
          st.set(var, InitState::Uninit);
        } else {
          st.set(var, InitState::Init); // aliases are always initialized
        }
        return false;
      }
      case StmtKind::While: {
        const WhileStmt* w = static_cast<const WhileStmt*>(s);
        readExpr(w->condition, st);
        InitStates bodyEntry = st;
        InitStates bodyExit;
        std::size_t breakBase = breakStates_.size();
        checkBlock(w->body, bodyEntry, &bodyExit);
        // Merging loop back-edge: states after the loop come from the entry
        // state only (body writes do not prove initialization, §6.2 [2]).
        for (std::size_t i = breakBase; i < breakStates_.size(); ++i) {
          bodyExit = InitStates::merge(bodyExit, breakStates_[i]);
        }
        breakStates_.resize(breakBase);
        st = InitStates::merge(bodyEntry, bodyExit);
        return false;
      }
      case StmtKind::ForRange: {
        const ForRangeStmt* f = static_cast<const ForRangeStmt*>(s);
        readExpr(f->start, st);
        readExpr(f->stop, st);
        readExpr(f->step, st);
        InitStates bodyEntry = st;
        bodyEntry.set(f->variable, InitState::Init);
        InitStates bodyExit;
        std::size_t breakBase = breakStates_.size();
        checkBlock(f->body, bodyEntry, &bodyExit);
        for (std::size_t i = breakBase; i < breakStates_.size(); ++i) {
          bodyExit = InitStates::merge(bodyExit, breakStates_[i]);
        }
        breakStates_.resize(breakBase);
        bodyExit.map.erase(f->variable);
        st = bodyExit;
        return false;
      }
      case StmtKind::ForEach: {
        const ForEachStmt* f = static_cast<const ForEachStmt*>(s);
        readExpr(f->iterable, st);
        InitStates bodyEntry = st;
        bodyEntry.set(f->variable, InitState::Init);
        InitStates bodyExit;
        std::size_t breakBase = breakStates_.size();
        checkBlock(f->body, bodyEntry, &bodyExit);
        for (std::size_t i = breakBase; i < breakStates_.size(); ++i) {
          bodyExit = InitStates::merge(bodyExit, breakStates_[i]);
        }
        breakStates_.resize(breakBase);
        bodyExit.map.erase(f->variable);
        st = bodyExit;
        return false;
      }
      case StmtKind::Return: {
        const ReturnStmt* r = static_cast<const ReturnStmt*>(s);
        readExpr(r->value, st);
        // A constructor's `return;` is a normal exit path: fields must be set.
        if (fn_->isConstructor) verifyFields(st, s->span);
        return true;
      }
      case StmtKind::Break: {
        breakStates_.push_back(st);
        return true;
      }
      case StmtKind::Continue: return true;
      case StmtKind::Yield: {
        readExpr(static_cast<const YieldStmt*>(s)->value, st);
        return false;
      }
    }
    return false;
  }

  // Records initialization writes performed directly by an expression and
  // handles flow through if/match expressions (path merging, §6.2 [2]).
  void applyExprFlow(Expr* e, InitStates& st, bool* terminated = nullptr) {
    if (!e) return;
    switch (e->kind) {
      case ExprKind::If: {
        If* i = static_cast<If*>(e);
        readExpr(i->condition, st);
        InitStates thenSt = st;
        collectTrueInit(i->condition, thenSt);
        InitStates thenExit;
        bool thenTerm = checkBlock(i->thenBlock, thenSt, &thenExit);
        InitStates elseExit = st;
        bool elseTerm = false;
        if (i->elseBranch) {
          if (i->elseBranch->kind == ExprKind::Block) {
            elseTerm = checkBlock(static_cast<Block*>(i->elseBranch), st, &elseExit);
          } else if (i->elseBranch->kind == ExprKind::If) {
            elseExit = st;
            applyExprFlow(i->elseBranch, elseExit, &elseTerm);
          }
        }
        if (thenTerm && elseTerm) {
          if (terminated) *terminated = true;
        } else if (thenTerm) {
          st = elseExit;
        } else if (elseTerm) {
          st = thenExit;
        } else {
          st = InitStates::merge(thenExit, elseExit);
        }
        return;
      }
      case ExprKind::Match: {
        Match* m = static_cast<Match*>(e);
        readExpr(m->subject, st);
        InitStates merged;
        bool first = true;
        bool allTerm = !m->arms.empty();
        for (const MatchArm& arm : m->arms) {
          InitStates armExit;
          bool armTerm = checkBlock(arm.body, st, &armExit);
          allTerm = allTerm && armTerm;
          if (first) {
            merged = armExit;
            first = false;
          } else {
            merged = InitStates::merge(merged, armExit);
          }
        }
        if (m->elseBlock) {
          InitStates elseExit;
          bool elseTerm = checkBlock(m->elseBlock, st, &elseExit);
          allTerm = allTerm && elseTerm;
          merged = first ? elseExit : InitStates::merge(merged, elseExit);
        } else {
          allTerm = false;
          merged = first ? st : InitStates::merge(merged, st);
        }
        st = merged;
        if (terminated) *terminated = allTerm;
        return;
      }
      case ExprKind::Assign: {
        Assign* a = static_cast<Assign*>(e);
        if (a->target->kind == ExprKind::DeclRef) {
          VarDecl* var = static_cast<DeclRef*>(a->target)->var;
          if (var->binding == BindingMode::Value) {
            st.set(var, InitState::Init);
          } else {
            writtenThrough.insert(var);
          }
        } else {
          // Field writes through self count as constructor initialization.
          if (a->target->kind == ExprKind::Field) {
            Field* tf = static_cast<Field*>(a->target);
            if (tf->decl && tf->decl->kind == Decl::Kind::Var) {
              st.set(tf->decl->var, InitState::Init);
            }
          }
          readExpr(a->target, st);
          const Expr* root = a->target;
          while (root->kind == ExprKind::Field || root->kind == ExprKind::Index) {
            root = root->kind == ExprKind::Field
                       ? static_cast<const Field*>(root)->object
                       : static_cast<const Index*>(root)->object;
          }
          if (root->kind == ExprKind::Read) root = static_cast<const Read*>(root)->place;
          if (root->kind == ExprKind::DeclRef) {
            VarDecl* var = static_cast<const DeclRef*>(root)->var;
            if (var->binding != BindingMode::Value) writtenThrough.insert(var);
          }
        }
        readExpr(a->value, st);
        break;
      }
      case ExprKind::MultiAssign: {
        MultiAssign* m = static_cast<MultiAssign*>(e);
        for (Expr* t : m->targets) {
          if (t->kind == ExprKind::DeclRef) {
            VarDecl* var = static_cast<DeclRef*>(t)->var;
            if (var->binding == BindingMode::Value) st.set(var, InitState::Init);
            else writtenThrough.insert(var);
          } else {
            readExpr(t, st);
          }
        }
        for (Expr* v : m->values) readExpr(v, st);
        break;
      }
      case ExprKind::Call: {
        Call* c = static_cast<Call*>(e);
        if (c->receiver &&
            (c->receiverEffect == ParameterEffectKind::InitializeOnNormalReturn ||
             c->receiverEffect == ParameterEffectKind::InitializeOnTrueReturn) &&
            c->receiver->kind == ExprKind::DeclRef) {
          st.set(static_cast<DeclRef*>(c->receiver)->var, InitState::Init);
        }
        for (const CallArg& ca : c->args) {
          if (!ca.expression) continue;
          if (ca.effect == ParameterEffectKind::InitializeOnNormalReturn &&
              ca.expression->kind == ExprKind::BindRef) {
            BindRef* br = static_cast<BindRef*>(ca.expression);
            if (br->place->kind == ExprKind::DeclRef) {
              VarDecl* var = static_cast<DeclRef*>(br->place)->var;
              if (var->binding == BindingMode::Value) st.set(var, InitState::Init);
              else writtenThrough.insert(var);
            } else {
              const Expr* root = br->place;
              while (root->kind == ExprKind::Field || root->kind == ExprKind::Index) {
                root = root->kind == ExprKind::Field
                           ? static_cast<const Field*>(root)->object
                           : static_cast<const Index*>(root)->object;
              }
              if (root->kind == ExprKind::Read) root = static_cast<const Read*>(root)->place;
              if (root->kind == ExprKind::DeclRef) {
                writtenThrough.insert(static_cast<const DeclRef*>(root)->var);
              }
            }
          }
        }
        break;
      }
      default:
        readExpr(e, st);
        break;
    }
  }

  // InitializeOnTrueReturn: input_int(n) succeeding proves n initialized on
  // the true path only (契约 §9.8, §17.11).
  void collectTrueInit(Expr* cond, InitStates& thenSt) {
    if (!cond || cond->kind != ExprKind::Call) return;
    Call* c = static_cast<Call*>(cond);
    // Read the callee's DECLARED effects: call-site effects are patched only
    // after the flow passes (finalizeSummaries runs later).
    for (std::size_t i = 0; i < c->args.size(); ++i) {
      ParameterEffectKind eff =
          i < c->callee->paramEffects.size() ? c->callee->paramEffects[i]
                                             : c->args[i].effect;
      if (eff != ParameterEffectKind::InitializeOnTrueReturn) continue;
      if (!c->args[i].expression || c->args[i].expression->kind != ExprKind::BindRef) {
        continue;
      }
      BindRef* br = static_cast<BindRef*>(c->args[i].expression);
      if (br->place->kind != ExprKind::DeclRef) continue;
      VarDecl* var = static_cast<DeclRef*>(br->place)->var;
      if (var->binding == BindingMode::Value) thenSt.set(var, InitState::Init);
    }
  }
};

} // namespace

namespace nova {

bool Sema::warnDeadCode(const Stmt*) { return true; }

void Sema::checkDefiniteInit(FuncDecl* fn) {
  if (!fn->body) return;
  FlowVisitor visitor(*this, fn);
  visitor.run(fn->body);
  fn->flowWrittenThrough = std::move(visitor.writtenThrough);
  fn->flowReadThrough = std::move(visitor.readThrough);
}

// ---------------------------------------------------------------------------
// Borrow lifetimes (§7, 契约 §14).
// ---------------------------------------------------------------------------

static void walkAliasBindingsExpr(Sema& sema, Expr* e);

static void walkAliasBindings(Sema& sema, Block* b) {
  for (const Stmt* s : b->statements) {
    switch (s->kind) {
      case StmtKind::DeclStmt: {
        const DeclStmt* ds = static_cast<const DeclStmt*>(s);
        if (ds->decl->kind == Decl::Kind::Var && ds->decl->var->initializer &&
            ds->decl->var->initializer->kind == ExprKind::BindRef) {
          BindRef* bind = static_cast<BindRef*>(ds->decl->var->initializer);
          Scope* aliasRegion = ds->decl->scope ? ds->decl->scope : b->scope;
          Scope* referentLifetime = sema.lifetimeOfPlacePublic(bind->place);
          if (referentLifetime && aliasRegion &&
              !Sema::scopeWithinPublic(aliasRegion, referentLifetime)) {
            sema.diags.report(
                Severity::Error, diag::BorrowLifetime,
                "reference '" + ds->decl->name +
                    "' would outlive the object it refers to (§2.2 [3], §7.1)",
                ds->decl->span);
          }
        }
        break;
      }
      case StmtKind::While:
        walkAliasBindings(sema, static_cast<const WhileStmt*>(s)->body);
        break;
      case StmtKind::ForRange:
        walkAliasBindings(sema, static_cast<const ForRangeStmt*>(s)->body);
        break;
      case StmtKind::ForEach:
        walkAliasBindings(sema, static_cast<const ForEachStmt*>(s)->body);
        break;
      case StmtKind::ExprStmt:
        walkAliasBindingsExpr(sema, static_cast<const ExprStmt*>(s)->expr);
        break;
      default:
        break;
    }
  }
  if (b->tail) walkAliasBindingsExpr(sema, b->tail);
}

static void walkAliasBindingsExpr(Sema& sema, Expr* e) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::Block:
      walkAliasBindings(sema, static_cast<Block*>(e));
      break;
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      walkAliasBindingsExpr(sema, i->thenBlock);
      walkAliasBindingsExpr(sema, i->elseBranch);
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      for (const MatchArm& arm : m->arms) walkAliasBindingsExpr(sema, arm.body);
      walkAliasBindingsExpr(sema, m->elseBlock);
      break;
    }
    default:
      break;
  }
}

void Sema::checkAliasBindingLifetimes(Block* b) { walkAliasBindings(*this, b); }

static void checkReturnFacts(Sema& sema, FuncDecl* fn, Expr* e);

void Sema::checkBorrowReturns(FuncDecl* fn, Block* b) {
  for (const Stmt* s : b->statements) {
    if (s->kind == StmtKind::Return) {
      const ReturnStmt* r = static_cast<const ReturnStmt*>(s);
      if (r->value && r->value->kind == ExprKind::BindRef) {
        const BindRef* bind = static_cast<const BindRef*>(r->value);
        BorrowFact* fact = bind->info.borrow;
        if (!fact) fact = exposeFactForPlacePublic(bind->place);
        if (fact) classifyBorrowReturn(fn, fact, r->span);
      }
    } else if (s->kind == StmtKind::ExprStmt) {
      checkReturnFacts(*this, fn, static_cast<const ExprStmt*>(s)->expr);
    }
  }
  if (b->tail) checkReturnFacts(*this, fn, b->tail);
}

static void checkReturnFacts(Sema& sema, FuncDecl* fn, Expr* e) {
  if (!e) return;
  switch (e->kind) {
    case ExprKind::If: {
      If* i = static_cast<If*>(e);
      checkReturnFacts(sema, fn, i->thenBlock);
      checkReturnFacts(sema, fn, i->elseBranch);
      break;
    }
    case ExprKind::Match: {
      Match* m = static_cast<Match*>(e);
      for (const MatchArm& arm : m->arms) checkReturnFacts(sema, fn, arm.body);
      checkReturnFacts(sema, fn, m->elseBlock);
      break;
    }
    case ExprKind::Block: {
      Block* b = static_cast<Block*>(e);
      for (const Stmt* s : b->statements) {
        if (s->kind == StmtKind::Return) {
          const ReturnStmt* r = static_cast<const ReturnStmt*>(s);
          if (r->value && r->value->kind == ExprKind::BindRef) {
            const BindRef* bind = static_cast<const BindRef*>(r->value);
            BorrowFact* fact = bind->info.borrow;
            if (fact) sema.classifyBorrowReturn(fn, fact, r->span);
          }
        }
      }
      break;
    }
    default:
      break;
  }
}

void Sema::checkBorrowLifetimes(FuncDecl* fn) {
  if (!fn->body) return;
  checkAliasBindingLifetimes(fn->body);
  if (fn->result.mode != ResultMode::Value) {
    checkBorrowReturns(fn, fn->body);
  }
}

void Sema::classifyBorrowReturn(FuncDecl* fn, BorrowFact* fact, SourceRange span) {
  switch (fact->origin) {
    case BorrowOrigin::LocalSlot:
      error(diag::BorrowLifetime,
            "returning a reference to a local variable is forbidden: the storage "
            "dies at function exit (§7.1 [4])",
            span);
      break;
    case BorrowOrigin::ParameterSlot:
      error(diag::BorrowLifetime,
            "returning a reference to a by-value parameter's slot is forbidden (契约 §14.2)",
            span);
      break;
    case BorrowOrigin::ParameterBorrow:
      if (fact->rootDecl) {
        for (std::size_t i = 0; i < fn->params.size(); ++i) {
          if (fn->params[i] == fact->rootDecl) {
            fn->returnedBorrowParams.push_back(static_cast<std::uint32_t>(i));
            break;
          }
        }
      }
      break;
    case BorrowOrigin::StaticStorage:
      fn->mayReturnStaticBorrow = true;
      break;
    case BorrowOrigin::HeapInterior:
      fn->mayReturnHeapBorrow = true;
      break;
    case BorrowOrigin::View:
      // Views may escape only when the owner is retained. The AST always
      // records the view fact with its owner chain (契约 §10.3/§18.3 P02);
      // whether the runtime ABI can keep the owner alive is a pending
      // interface issue, not a language error (S-38: 不能反向禁止合法源码).
      fn->mayReturnHeapBorrow = true;
      break;
  }
}

Scope* Sema::lifetimeOfPlacePublic(Expr* place) { return lifetimeOfPlace(place); }
BorrowFact* Sema::exposeFactForPlacePublic(Expr* place) { return factForPlace(place); }

// ---------------------------------------------------------------------------
// Summaries, main, reserved names.
// ---------------------------------------------------------------------------

void Sema::finalizeSummary(FuncDecl* fn) {
  if (fn->builtin != BuiltinOp::None) return; // declared effects stand
  if (!fn->body) return;                      // imported: declared/conservative effects
  fn->paramEffects.clear();
  for (VarDecl* p : fn->params) {
    if (p->binding == BindingMode::Value) {
      fn->paramEffects.push_back(ParameterEffectKind::Read);
      continue;
    }
    bool written = fn->flowWrittenThrough.count(p) > 0;
    bool read = fn->flowReadThrough.count(p) > 0;
    ParameterEffectKind effect = ParameterEffectKind::None;
    if (written && read) effect = ParameterEffectKind::ReadWrite;
    else if (written) effect = ParameterEffectKind::Write;
    else if (read) effect = ParameterEffectKind::Read;
    fn->paramEffects.push_back(effect);
  }
  if (fn->selfParam) {
    bool written = fn->flowWrittenThrough.count(fn->selfParam) > 0;
    bool read = fn->flowReadThrough.count(fn->selfParam) > 0;
    if (written && read) fn->receiverEffect = ParameterEffectKind::ReadWrite;
    else if (written) fn->receiverEffect = ParameterEffectKind::Write;
    else if (read) fn->receiverEffect = ParameterEffectKind::Read;
    else fn->receiverEffect = ParameterEffectKind::None;
  }
}

void Sema::finalizeSummaries() {
  for (ModuleInfo* module : allModules_) {
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func) finalizeSummary(d->func);
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Func) finalizeSummary(m->func);
        }
        if (d->klass->synthesizedCtor) finalizeSummary(d->klass->synthesizedCtor);
      }
    }
  }
  // Patch call sites with the finalized effects (契约 §9.2/§14.3).
  for (Call* c : recordedCalls_) {
    FuncDecl* target = c->callee;
    for (std::size_t i = 0; i < c->args.size(); ++i) {
      if (i < target->paramEffects.size() &&
          !(target->hasTypedVariadicTail && target->paramEffects.size() == 1 && i > 0)) {
        c->args[i].effect = target->paramEffects[i];
      } else {
        c->args[i].effect = ParameterEffectKind::Read; // variadic tail or unspecified
      }
    }
    c->receiverEffect = target->receiverEffect;
    if (c->info.category == Category::Borrow && !c->info.borrow) {
      BorrowFact* fact = makeFact(BorrowOrigin::HeapInterior, nullptr, nullptr,
                                  c->callScope ? c->callScope : packageScope_);
      if (target->mayReturnStaticBorrow) fact->origin = BorrowOrigin::StaticStorage;
      c->info.borrow = fact;
    }
  }
}

void Sema::checkMain() {
  std::vector<FuncDecl*> mains;
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func && d->name == "main") mains.push_back(d->func);
    }
  }
  if (mains.empty()) return;
  if (mains.size() > 1) {
    error(diag::MainSignature,
          "an executable program must have exactly one 'main' function (§8.1 [5])",
          mains[1]->decl->span);
  }
  for (FuncDecl* fn : mains) {
    if (!fn->params.empty()) {
      error(diag::MainSignature, "'main' must not take parameters (§8.1 [5])", fn->decl->span);
    }
    if (!fn->result.type || !fn->result.type->isInt()) {
      error(diag::MainSignature, "'main' must return int (§8.1 [5])", fn->decl->span);
    }
    if (fn->isGenerator()) {
      error(diag::MainSignature, "'main' must not be a generator", fn->decl->span);
    }
  }
}

void Sema::checkReservedNames() {
  auto isReserved = [](const std::string& n) {
    return n.size() >= 4 && n.substr(0, 2) == "__" && n.substr(n.size() - 2) == "__" &&
           n != "__constructor__" && n != "__to_string__";
  };
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (isReserved(d->name)) {
        error(diag::Syntax,
              "identifier '" + d->name + "' uses the reserved '__name__' form (§10.6 [2])",
              d->span);
      }
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (isReserved(m->name)) {
            error(diag::Syntax,
                  "identifier '" + m->name + "' uses the reserved '__name__' form (§10.6 [2])",
                  m->span);
          }
        }
      }
    }
  }
}

void Sema::checkReturnPaths(FuncDecl* fn) {
  if (!fn->body || fn->isGenerator()) return;
  if (fn->result.mode == ResultMode::Value) {
    if (fn->result.type && fn->result.type->isVoid()) return;
    if (!fn->result.type) return; // no valued returns → void
    if (fn->body->info.completion != Completion::NoNormalCompletion) {
      error(diag::MissingReturn,
            "non-void function '" + fn->decl->name +
                "' has a path that reaches the end of the body without returning (§8.1 [4])",
            fn->decl->span);
    }
  }
}

void Sema::runFlowChecks() {
  // Normalize result types: functions without valued returns yield void (S-32).
  for (ModuleInfo* module : userModules_) {
    auto normalize = [&](FuncDecl* fn) {
      if (fn && fn->result.mode == ResultMode::Value && !fn->result.type) {
        fn->result.type = bty_.Void;
      }
    };
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func) normalize(d->func);
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Func) normalize(m->func);
        }
        if (d->klass->synthesizedCtor) normalize(d->klass->synthesizedCtor);
      }
    }
  }
  for (ModuleInfo* module : userModules_) {
    for (Decl* d : module->decls) {
      if (d->kind == Decl::Kind::Func && d->func->body) {
        checkReturnPaths(d->func);
        checkDefiniteInit(d->func);
        checkBorrowLifetimes(d->func);
      }
      if (d->kind == Decl::Kind::Class) {
        for (Decl* m : d->klass->members) {
          if (m->kind == Decl::Kind::Func && m->func->body) {
            checkReturnPaths(m->func);
            checkDefiniteInit(m->func);
            checkBorrowLifetimes(m->func);
          }
        }
        if (d->klass->synthesizedCtor && d->klass->synthesizedCtor->body) {
          checkReturnPaths(d->klass->synthesizedCtor);
          checkDefiniteInit(d->klass->synthesizedCtor);
          checkBorrowLifetimes(d->klass->synthesizedCtor);
        }
      }
    }
  }
  finalizeSummaries();
  checkMain();
  checkReservedNames();
}

} // namespace nova
