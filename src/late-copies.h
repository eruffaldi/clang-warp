// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// --warp-late-copies: the threads that compile the chunks of a streamed file copy the small functions of earlier chunks
// themselves, in place of clang's front end. Included once, by clang-warp.cpp.
//
// The small functions of a chunk are written once as bitcode, by the first thread that needs them: the chunk's own,
// before it optimizes, or that of a later chunk. A chunk only sees smaller numbers, so the output does not depend on
// which thread comes first.

#pragma once

// All globals that a function mentions, also through constants.
template <class F> void eachGlobal(const Function &f, F visit) {
  DenseSet<const Constant *> seen;
  SmallVector<const Constant *, 16> work;
  for (const Instruction &in : instructions(f))
    for (const Use &u : in.operands())
      if (auto *c = dyn_cast<Constant>(u.get())) work.push_back(c);
  while (!work.empty()) {
    const Constant *c = work.pop_back_val();
    if (!seen.insert(c).second) continue;
    if (auto *g = dyn_cast<GlobalValue>(c)) {
      visit(*g);
      continue;
    }
    for (const Use &u : c->operands())
      if (auto *o = dyn_cast<Constant>(u.get())) work.push_back(o);
  }
}

class LateCopies {
  struct Source {
    std::once_flag once;
    Module *module = nullptr;  // valid until the bitcode is written
    std::vector<std::string> names;
    SmallVector<char, 0> bitcode;
  };
  std::mutex m;                 // for the two containers; a Source is complete before a later chunk can look for it
  std::deque<Source> sources;   // by chunk
  StringMap<unsigned> where;    // promoted name -> chunk

  // Declares in the new module what the copied functions mention; private data, such as strings, comes along.
  struct Outside : ValueMaterializer {
    Module &to;
    ValueToValueMapTy &map;
    Outside(Module &to, ValueToValueMapTy &map) : to(to), map(map) {}
    Value *materialize(Value *v) override {
      if (auto *f = dyn_cast<Function>(v)) {
        auto *n = Function::Create(f->getFunctionType(), f->hasExternalWeakLinkage() ? f->getLinkage() : GlobalValue::ExternalLinkage,
                                   f->getAddressSpace(), f->getName(), &to);
        n->copyAttributesFrom(f);
        n->setPersonalityFn(nullptr);
        n->setPrefixData(nullptr);
        n->setPrologueData(nullptr);
        return n;
      }
      if (auto *g = dyn_cast<GlobalVariable>(v)) {
        bool own = g->hasLocalLinkage();
        auto *n = new GlobalVariable(to, g->getValueType(), g->isConstant(),
                                     own || g->hasExternalWeakLinkage() ? g->getLinkage() : GlobalValue::ExternalLinkage,
                                     nullptr, g->getName(), nullptr, g->getThreadLocalMode(), g->getAddressSpace());
        n->copyAttributesFrom(g);
        map[v] = n;
        if (own) n->setInitializer(MapValue(g->getInitializer(), map, RF_None, nullptr, this));
        return n;
      }
      return nullptr;
    }
  };

  static void write(Source &s) {
    if (s.names.empty()) return;
    Module &from = *s.module;
    Module to("copies", from.getContext());
    to.setDataLayout(from.getDataLayout());
    to.setTargetTriple(from.getTargetTriple());
    ValueToValueMapTy map;
    std::vector<std::pair<Function *, Function *>> pairs;
    for (const std::string &name : s.names) {
      Function *f = from.getFunction(name);
      auto *n = Function::Create(f->getFunctionType(), GlobalValue::AvailableExternallyLinkage, f->getAddressSpace(), name, &to);
      n->copyAttributesFrom(f);
      map[f] = n;
      auto a = n->arg_begin();
      for (Argument &x : f->args()) map[&x] = &*a++;
      pairs.push_back({f, n});
    }
    Outside outside(to, map);
    for (auto &[f, n] : pairs) {
      SmallVector<ReturnInst *, 4> returns;
      CloneFunctionInto(n, f, map, CloneFunctionChangeType::DifferentModule, returns, "", nullptr, nullptr, &outside);
      n->setLinkage(GlobalValue::AvailableExternallyLinkage);
    }
    if (NamedMDNode *cu = to.getNamedMetadata("llvm.dbg.cu"); cu && !cu->getNumOperands()) cu->eraseFromParent();
    BitcodeWriter w(s.bitcode);
    w.writeModule(to, /*ShouldPreserveUseListOrder=*/false);
    w.writeSymtab();
    w.writeStrtab();
  }

public:
  // The front end, when it closes a chunk. Chunks come in order.
  void add(Module *module, std::vector<std::string> names) {
    std::lock_guard<std::mutex> l(m);
    unsigned chunk = unsigned(sources.size());
    for (auto &n : names) where[n] = chunk;
    Source &s = sources.emplace_back();
    s.module = module;
    s.names = std::move(names);
  }
  // A chunk must call this for itself before it changes or frees its module, even if it is not compiled in the end.
  void prepare(unsigned chunk) {
    Source *s;
    {
      std::lock_guard<std::mutex> l(m);
      if (chunk >= sources.size()) return;
      s = &sources[chunk];
    }
    std::call_once(s->once, [s] { write(*s); });
  }
  // Copies what the module mentions, then what those copies mention.
  bool import(Module &to, unsigned chunk, std::string &error) {
    StringSet<> done;
    IRMover mover(to);
    for (;;) {
      std::map<unsigned, std::vector<std::string>> want;
      {
        std::lock_guard<std::mutex> l(m);
        for (const Function &f : to) {
          if (!f.isDeclaration() || f.use_empty()) continue;
          auto it = where.find(f.getName());
          if (it != where.end() && it->second < chunk && done.insert(f.getName()).second)
            want[it->second].push_back(f.getName().str());
        }
      }
      if (want.empty()) return true;
      for (auto &[from, names] : want) {
        prepare(from);
        const SmallVector<char, 0> *bitcode;
        {
          std::lock_guard<std::mutex> l(m);
          bitcode = &sources[from].bitcode;
        }
        auto src = getLazyBitcodeModule(MemoryBufferRef(StringRef(bitcode->data(), bitcode->size()), "copies"), to.getContext());
        if (!src) return error = toString(src.takeError()), false;
        std::vector<GlobalValue *> link;
        for (const std::string &n : names) {
          Function *f = (*src)->getFunction(n);
          if (Error e = f->materialize()) return error = toString(std::move(e)), false;
          link.push_back(f);
        }
        if (Error e = mover.move(std::move(*src), link, [](GlobalValue &, IRMover::ValueAdder) {}, /*IsPerformingImport=*/true))
          return error = toString(std::move(e)), false;
      }
    }
  }
};
