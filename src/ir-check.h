// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Compares the IR of a file that was cut into pieces with the IR of the whole file. Included by clang-warp.cpp.

#pragma once

using NameMap = DenseMap<const GlobalValue *, std::string>;  // promoted symbol -> name in the source

// Hashes a definition so that two modules made from the same source give the same value: numbering, private names
// and promoted names do not count; everything that can change behaviour does.
class IrHash {
  const NameMap &original;
  DenseMap<const Constant *, uint64_t> constants;
  DenseMap<Type *, uint64_t> types;
  DenseMap<const Value *, unsigned> local;
  unsigned typeDepth = 0;

  static uint64_t mix(uint64_t a, uint64_t b) { return hash_combine(a, b); }
  static uint64_t text(StringRef s) { return xxh3_64bits(s); }

  // "f.x.12" and ".str.7" are numbered by module
  static StringRef base(StringRef n) {
    StringRef b = n.rtrim("0123456789");
    return b.size() < n.size() && b.ends_with(".") ? b.drop_back() : n;
  }
  uint64_t type(Type *t) {
    if (auto it = types.find(t); it != types.end()) return it->second;
    uint64_t h = mix(t->getTypeID(), t->isIntegerTy() ? t->getIntegerBitWidth() : 0);
    if (auto *a = dyn_cast<ArrayType>(t)) h = mix(h, a->getNumElements());
    if (auto *v = dyn_cast<VectorType>(t)) h = mix(h, v->getElementCount().getKnownMinValue());
    if (auto *p = dyn_cast<PointerType>(t)) h = mix(h, p->getAddressSpace());
    if (auto *f = dyn_cast<FunctionType>(t)) h = mix(h, f->isVarArg());
    if (auto *s = dyn_cast<StructType>(t)) h = mix(h, s->isPacked() + 2 * s->isOpaque());
    if (typeDepth < 24) {
      ++typeDepth;
      for (Type *e : t->subtypes()) h = mix(h, type(e));
      --typeDepth;
    }
    return types[t] = h;
  }
  uint64_t attributes(AttributeList l) {
    uint64_t h = 1;
    for (unsigned i : l.indexes())
      for (Attribute a : l.getAttributes(i)) {
        h = mix(h, i);
        if (a.isTypeAttribute()) h = mix(h, mix(a.getKindAsEnum(), a.getValueAsType() ? type(a.getValueAsType()) : 0));
        else h = mix(h, text(a.getAsString()));
      }
    return h;
  }
  uint64_t metadata(const Metadata *m, unsigned depth) {
    if (!m || depth > 6) return 3;
    if (auto *s = dyn_cast<MDString>(m)) return text(s->getString());
    if (auto *c = dyn_cast<ConstantAsMetadata>(m)) return constant(c->getValue());
    uint64_t h = 5;
    if (auto *n = dyn_cast<MDNode>(m))
      for (const MDOperand &o : n->operands()) h = mix(h, o.get() == n ? 7 : metadata(o.get(), depth + 1));
    return h;
  }
  uint64_t global(const GlobalValue *g) {
    if (auto it = original.find(g); it != original.end()) return text(it->second);
    auto *v = dyn_cast<GlobalVariable>(g);
    if (v && v->hasLocalLinkage() && v->hasInitializer() && (v->hasPrivateLinkage() || v->getName().contains('.'))) {
      constants[g] = text(base(v->getName()).starts_with(".str") ? ".str" : base(v->getName()));  // breaks cycles
      return mix(constants[g], variable(*v));
    }
    return text(g->getName());
  }
  uint64_t constant(const Constant *c) {
    if (auto it = constants.find(c); it != constants.end()) return it->second;
    uint64_t h = mix(c->getValueID(), type(c->getType()));
    if (auto *g = dyn_cast<GlobalValue>(c)) h = global(g);
    else if (auto *i = dyn_cast<ConstantInt>(c)) h = mix(h, hash_value(i->getValue()));
    else if (auto *f = dyn_cast<ConstantFP>(c)) h = mix(h, hash_value(f->getValueAPF().bitcastToAPInt()));
    else if (auto *d = dyn_cast<ConstantDataSequential>(c)) h = mix(h, text(d->getRawDataValues()));
    else if (auto *b = dyn_cast<BlockAddress>(c)) {
      unsigned at = 0;
      for (const BasicBlock &x : *b->getFunction()) {
        if (&x == b->getBasicBlock()) break;
        ++at;
      }
      h = mix(mix(h, global(b->getFunction())), at);
    } else {
      if (auto *e = dyn_cast<ConstantExpr>(c)) {
        h = mix(h, e->getOpcode());
#if LLVM_VERSION_MAJOR == 18  // later, constants hold no comparisons
        if (e->isCompare()) h = mix(h, e->getPredicate());
#endif
        if (auto *gep = dyn_cast<GEPOperator>(e)) h = mix(mix(h, type(gep->getSourceElementType())), gep->isInBounds());
      }
      for (const Use &u : c->operands()) h = mix(h, constant(cast<Constant>(u.get())));
    }
    return constants[c] = h;
  }
  uint64_t operand(const Value *v) {
    if (auto *c = dyn_cast<Constant>(v)) return constant(c);
    if (auto it = local.find(v); it != local.end()) return mix(11, it->second);
    if (auto *a = dyn_cast<InlineAsm>(v))
      return mix(mix(text(a->getAsmString()), text(a->getConstraintString())),
                 a->hasSideEffects() + 2 * a->isAlignStack() + 4 * a->getDialect());
    if (auto *m = dyn_cast<MetadataAsValue>(v)) return metadata(m->getMetadata(), 0);
    return 13;
  }

public:
  explicit IrHash(const NameMap &names) : original(names) {}

  uint64_t variable(const GlobalVariable &v) {
    uint64_t h = mix(type(v.getValueType()), v.isConstant() + 2 * v.isThreadLocal() + 4 * v.hasSection());
    h = mix(mix(h, v.getAlign() ? v.getAlign()->value() : 0), text(v.getSection()));
    h = mix(h, unsigned(v.getUnnamedAddr()));
    return v.hasInitializer() ? mix(h, constant(v.getInitializer())) : h;
  }
  uint64_t function(const Function &f) {
    local.clear();
    unsigned id = 0;
    for (const Argument &a : f.args()) local[&a] = id++;
    for (const BasicBlock &b : f) {
      local[&b] = id++;
      for (const Instruction &i : b) local[&i] = id++;
    }
    uint64_t h = mix(type(f.getFunctionType()), attributes(f.getAttributes()));
    h = mix(mix(h, f.getCallingConv()), text(f.getSection()));
    for (const BasicBlock &b : f)
      for (const Instruction &i : b) {
        h = mix(mix(h, i.getOpcode()), type(i.getType()));
        h = mix(h, i.getRawSubclassOptionalData());
        if (auto *c = dyn_cast<CmpInst>(&i)) h = mix(h, c->getPredicate());
        else if (auto *a = dyn_cast<AllocaInst>(&i)) h = mix(mix(h, type(a->getAllocatedType())), a->getAlign().value());
        else if (auto *l = dyn_cast<LoadInst>(&i))
          h = mix(mix(h, l->getAlign().value()), l->isVolatile() + 2 * unsigned(l->getOrdering()));
        else if (auto *s = dyn_cast<StoreInst>(&i))
          h = mix(mix(h, s->getAlign().value()), s->isVolatile() + 2 * unsigned(s->getOrdering()));
        else if (auto *r = dyn_cast<AtomicRMWInst>(&i))
          h = mix(mix(h, r->getOperation()), r->isVolatile() + 2 * unsigned(r->getOrdering()));
        else if (auto *x = dyn_cast<AtomicCmpXchgInst>(&i))
          h = mix(h, x->isVolatile() + 2 * x->isWeak() + 4 * unsigned(x->getSuccessOrdering())
                         + 64 * unsigned(x->getFailureOrdering()));
        else if (auto *e = dyn_cast<FenceInst>(&i)) h = mix(h, unsigned(e->getOrdering()));
        else if (auto *g = dyn_cast<GetElementPtrInst>(&i)) h = mix(h, type(g->getSourceElementType()));
        else if (auto *k = dyn_cast<CallBase>(&i)) {
          h = mix(mix(h, attributes(k->getAttributes())), k->getCallingConv());
          h = mix(h, type(k->getFunctionType()));
          if (auto *t = dyn_cast<CallInst>(k)) h = mix(h, t->getTailCallKind());
        } else if (auto *p = dyn_cast<PHINode>(&i)) {
          for (const BasicBlock *b2 : p->blocks()) h = mix(h, operand(b2));
        } else if (auto *v = dyn_cast<ExtractValueInst>(&i)) {
          for (unsigned x : v->indices()) h = mix(h, x);
        } else if (auto *w = dyn_cast<InsertValueInst>(&i)) {
          for (unsigned x : w->indices()) h = mix(h, x);
        } else if (auto *sh = dyn_cast<ShuffleVectorInst>(&i)) {
          for (int x : sh->getShuffleMask()) h = mix(h, uint64_t(x));
        }
        for (const Use &u : i.operands()) h = mix(h, operand(u.get()));
        SmallVector<std::pair<unsigned, MDNode *>, 4> md;
        i.getAllMetadataOtherThanDebugLoc(md);
        for (auto &[kind, node] : md) h = mix(mix(h, kind), metadata(node, 0));
      }
    return h;
  }
};

struct Definition {
  uint64_t hash;
  bool strong;  // external linkage in the source
};
using Definitions = std::map<std::string, Definition>;

// Named definitions that a module must provide: not imported copies, nor private data (that counts with its users).
Definitions definitions(Module &m, const NameMap &original) {
  Definitions d;
  IrHash h(original);
  auto name = [&](const GlobalValue &g) {
    auto it = original.find(&g);
    return it != original.end() ? it->second : g.getName().str();
  };
  // Copies made for inlining are listed under "name (import)": they must be equal too.
  for (const Function &f : m)
    if (!f.isDeclaration())
      d[name(f) + (f.hasAvailableExternallyLinkage() ? " (import)" : "")] = {h.function(f), !f.hasLocalLinkage() && !original.count(&f)};
  for (const GlobalVariable &g : m.globals()) {
    if (!g.hasInitializer() || g.hasAvailableExternallyLinkage()) continue;
    if (g.hasLocalLinkage() && (g.hasPrivateLinkage() || g.getName().contains('.'))) continue;
    if (g.getName().starts_with("llvm.")) continue;
    d[name(g)] = {h.variable(g), !g.hasLocalLinkage() && !original.count(&g)};
  }
  return d;
}
