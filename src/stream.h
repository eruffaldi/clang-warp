// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Streaming compilation of one C file (--warp-stream). Included once, by clang-warp.cpp.
//
// clang parses the file once, on one thread. Whenever enough functions are ready, their module is closed and goes to
// a free thread, and clang goes on with a new module in a new LLVMContext. So optimization and code generation
// overlap with parsing, and nothing is written or read back.
//
//   - Every function and variable is defined in the chunk where clang meets its definition; tentative definitions go
//     to the last chunk, as clang completes them at the end of the file.
//   - Static names become hidden symbols with a unique name, because later chunks may mention them.
//   - Small static functions of earlier chunks are offered to clang again in each new module: it emits them only if
//     they are used, and they become available_externally copies for inlining. Functions defined later in the file
//     cannot be inlined into earlier chunks.
//
// Anything it cannot handle cancels the chunks and compiles the whole file in the usual way.

#pragma once

struct Chunk {
  std::unique_ptr<LLVMContext> context;  // destroyed after the module
  std::unique_ptr<Module> module;
  NameMap original;
  std::string largest;
  uint64_t weight = 0;
  unsigned number = 0;
  Clock::time_point ready;
};

class StreamConsumer : public clang::ASTConsumer {
  clang::CompilerInstance &ci;
  std::string file, suffix;
  LateCopies *late;          // set if other threads make the inlining copies
  StringSet<> early;         // functions that clang itself offers to later chunks
  std::function<void(std::unique_ptr<Chunk>)> emit;
  std::unique_ptr<clang::CodeGenerator> gen;
  std::unique_ptr<LLVMContext> context;

  StringSet<> statics;       // file-scope names with internal linkage
  StringSet<> defined;       // functions and variables that some chunk already defines
  StringSet<> forced;        // always_inline static functions: each chunk has its own copy, always inlined
  StringSet<> mentioned;     // static names that closed chunks use and do not define
  StringSet<> markedUsed;    // got a temporary "used" attribute, so that clang emits them at once
  std::vector<std::pair<std::string, clang::FunctionDecl *>> bodies;  // defined in the open chunk
  std::vector<clang::FunctionDecl *> offered;  // clang gets these again in each chunk, to use when mentioned
  std::vector<clang::DeclGroupRef> waiting;
  uint64_t waitingWeight = 0;
  uint64_t weight = 0;
  uint32_t top = 0;
  std::string largest;

public:
  std::string problem;
  unsigned chunks = 0;

  StreamConsumer(clang::CompilerInstance &ci, StringRef file, std::string suffix, LateCopies *late,
                 std::function<void(std::unique_ptr<Chunk>)> emit)
      : ci(ci), file(file), suffix(std::move(suffix)), late(late), emit(std::move(emit)),
        context(nullptr) {
    open();
  }
  ~StreamConsumer() override {
    gen.reset();  // before its context
  }

  void refuse(const std::string &why) {
    if (problem.empty()) problem = why;
  }
  // A new generator for each chunk: clang can also start a new module in the old one, but then it carries over
  // metadata of the old LLVMContext.
  void open() {
    gen.reset();
    context = std::make_unique<LLVMContext>();
    context->setDiscardValueNames(true);
    gen = codeGenerator(ci, file, *context);
  }
  void Initialize(clang::ASTContext &c) override { gen->Initialize(c); }
  void HandleInlineFunctionDefinition(clang::FunctionDecl *f) override { gen->HandleInlineFunctionDefinition(f); }
  void HandleInterestingDecl(clang::DeclGroupRef g) override { HandleTopLevelDecl(g); }
  void HandleTagDeclDefinition(clang::TagDecl *t) override { gen->HandleTagDeclDefinition(t); }
  void HandleTagDeclRequiredDefinition(const clang::TagDecl *t) override { gen->HandleTagDeclRequiredDefinition(t); }
  void CompleteExternalDeclaration(ExternalDecl *v) override { gen->CompleteExternalDeclaration(v); }

  void CompleteTentativeDefinition(clang::VarDecl *v) override {
    flush();
    bool mark = markUsed(v);
    gen->CompleteTentativeDefinition(v);
    if (mark) v->dropAttr<clang::UsedAttr>();
  }

  // clang delays local definitions until it sees a use, which may come in a later chunk or never.
  bool markUsed(clang::Decl *d) {
    auto *n = cast<clang::NamedDecl>(d);
    if (n->getFormalLinkage() != clang::Linkage::Internal || d->hasAttr<clang::UsedAttr>()) return false;
    d->addAttr(clang::UsedAttr::CreateImplicit(ci.getASTContext()));
    markedUsed.insert(n->getName());
    return true;
  }

  void note(clang::Decl *d) {
    using namespace clang;
    if (isa<FileScopeAsmDecl>(d)) return refuse("file-scope assembly");
    if (d->hasAttr<AliasAttr>() || d->hasAttr<IFuncAttr>() || d->hasAttr<WeakRefAttr>()) return refuse("an alias");
    if (d->hasAttr<CPUSpecificAttr>() || d->hasAttr<CPUDispatchAttr>() || d->hasAttr<TargetClonesAttr>())
      return refuse("function multiversioning");
    auto *n = dyn_cast<NamedDecl>(d);
    if (!n || !(isa<FunctionDecl>(d) || isa<VarDecl>(d))) return;
    if (n->getFormalLinkage() != Linkage::Internal) return;
    if (d->hasAttr<AsmLabelAttr>()) return refuse("a renamed static symbol");
    statics.insert(n->getName());
  }

  // Before clang makes any IR for it: an estimate good enough to keep a huge function apart.
  uint64_t expected(const clang::FunctionDecl *f) const {
    const clang::SourceManager &sm = ci.getSourceManager();
    unsigned a = sm.getFileOffset(sm.getExpansionLoc(f->getBeginLoc()));
    unsigned b = sm.getFileOffset(sm.getExpansionLoc(f->getEndLoc()));
    return b > a ? (b - a) / 14 : 0;
  }

  // Declarations wait until there are enough for a chunk: switching between parsing and making IR for every function
  // costs about a fifth of the front end in cache misses.
  bool HandleTopLevelDecl(clang::DeclGroupRef g) override {
    if (ci.getDiagnostics().hasErrorOccurred() || !problem.empty()) return true;
    clang::FunctionDecl *f = g.isSingleDecl() ? dyn_cast<clang::FunctionDecl>(g.getSingleDecl()) : nullptr;
    uint64_t w = f && f->doesThisDeclarationHaveABody() ? expected(f) : 0;
    if (waitingWeight > opts.chunkWeight / 4 && w > opts.chunkWeight / 2) flush(), close(false);
    waiting.push_back(g);
    waitingWeight += w;
    if (waitingWeight >= opts.chunkWeight) flush(), close(false);
    return true;
  }
  void flush() {
    std::vector<clang::DeclGroupRef> now;
    now.swap(waiting);
    waitingWeight = 0;
    for (clang::DeclGroupRef g : now) generate(g);
  }

  bool generate(clang::DeclGroupRef g) {
    if (!problem.empty()) return true;
    clang::FunctionDecl *f = g.isSingleDecl() ? dyn_cast<clang::FunctionDecl>(g.getSingleDecl()) : nullptr;
    if (f && !f->doesThisDeclarationHaveABody()) f = nullptr;
    for (clang::Decl *d : g) note(d);
    if (!problem.empty()) return true;
    if (f) {
      if (f->getFormalLinkage() == clang::Linkage::Internal && f->hasAttr<clang::AlwaysInlineAttr>()) {
        // Chunks that are already closed count on one shared definition.
        if (mentioned.contains(f->getName())) return refuse("an always_inline function that is used before its definition"), true;
        forced.insert(f->getName());
        offered.push_back(f);
        early.insert(f->getName());
        return gen->HandleTopLevelDecl(g);
      }
      if (f->isInlined() && f->getFormalLinkage() != clang::Linkage::Internal) {  // emitted on demand, or later
        offered.push_back(f);
        early.insert(f->getName());
        return gen->HandleTopLevelDecl(g);
      }
      bool mark = markUsed(f);
      gen->HandleTopLevelDecl(g);
      if (mark) f->dropAttr<clang::UsedAttr>();
      if (const Function *x = gen->GetModule()->getFunction(f->getName()); x && !x->isDeclaration()) {
        uint32_t w = x->getInstructionCount();
        weight += w;
        if (w > top) top = w, largest = f->getName().str();
        bodies.push_back({f->getName().str(), f});
      }
      return true;
    }
    SmallVector<clang::Decl *, 4> marked;
    for (clang::Decl *d : g)
      if (auto *v = dyn_cast<clang::VarDecl>(d))
        if (v->isThisDeclarationADefinition() == clang::VarDecl::Definition && markUsed(v)) marked.push_back(v);
    gen->HandleTopLevelDecl(g);
    for (clang::Decl *d : marked) d->dropAttr<clang::UsedAttr>();
    return true;
  }

  void HandleTranslationUnit(clang::ASTContext &) override {
    if (ci.getDiagnostics().hasErrorOccurred()) return;
    flush();
    if (problem.empty()) close(true);
  }

private:
  // Holds static data of its own. File-scope data is no obstacle: it gets one definition and a shared name.
  bool ownsData(const Function &f) const {
    DenseSet<const Constant *> seen;
    SmallVector<const Constant *, 16> work;
    for (const Instruction &in : instructions(f))
      for (const Use &u : in.operands())
        if (auto *c = dyn_cast<Constant>(u.get())) work.push_back(c);
    while (!work.empty()) {
      const Constant *c = work.pop_back_val();
      if (!seen.insert(c).second) continue;
      if (isa<BlockAddress>(c)) return true;
      if (auto *g = dyn_cast<GlobalVariable>(c)) {
        if (g->hasLocalLinkage() && !(g->isConstant() && g->hasGlobalUnnamedAddr()) && !statics.contains(g->getName()))
          return true;
        continue;
      }
      if (isa<GlobalValue>(c)) continue;
      for (const Use &u : c->operands())
        if (auto *o = dyn_cast<Constant>(u.get())) work.push_back(o);
    }
    return false;
  }

  void dropMarks(Module &m) {
    for (bool compiler : {false, true}) {
      SmallVector<GlobalValue *, 16> used;
      GlobalVariable *list = collectUsedGlobalVariables(m, used, compiler);
      if (!list) continue;
      list->eraseFromParent();
      erase_if(used, [&](GlobalValue *g) { return markedUsed.contains(g->getName()); });
      if (!used.empty()) compiler ? appendToCompilerUsed(m, used) : appendToUsed(m, used);
    }
  }

  // Linkage of the closed module. Returns the small functions that later chunks may inline.
  std::vector<clang::FunctionDecl *> settle(Module &m, NameMap &original) {
    dropMarks(m);
    bool nounwind = !ci.getLangOpts().Exceptions;
    StringMap<clang::FunctionDecl *> here;
    for (auto &[n, f] : bodies) here[n] = f;
    std::vector<clang::FunctionDecl *> small;
    // Names are read before any is changed.
    for (GlobalObject &g : m.global_objects()) {
      auto *f = dyn_cast<Function>(&g);
      if (f && f->isIntrinsic()) continue;
      std::string name = g.getName().str();
      bool local = statics.contains(name), definition = !g.isDeclaration();
      if (f && definition && forced.contains(name)) {
        if (f->hasAddressTaken()) refuse("the address of an always_inline function");
        if (ownsData(*f)) refuse("an always_inline function with its own data");
        continue;  // stays local to this chunk
      }
      if (definition && !g.hasAvailableExternallyLinkage()) {
        if (g.hasLocalLinkage() && !local) continue;  // strings, static data of a function
        if (name.empty() || StringRef(name).starts_with("llvm.")) continue;
        bool first = f ? here.count(name) != 0 : !defined.contains(name);
        if (f && !first && !defined.contains(name)) first = true;  // an inline function clang emits on demand
        if (first) {
          if (!defined.insert(name).second) refuse("a function defined twice: " + name);
          if (f && local && f->getInstructionCount() <= opts.importLimit) {
            clang::FunctionDecl *d = here.lookup(name);
            if (d && !f->hasFnAttribute(Attribute::NoInline) && !f->hasOptNone() && !f->isVarArg()
                && !f->hasFnAttribute(Attribute::Naked) && !f->hasSection() && !d->hasAttr<clang::ConstructorAttr>()
                && !d->hasAttr<clang::DestructorAttr>() && !d->hasAttr<clang::UsedAttr>() && !ownsData(*f))
              small.push_back(d);
          }
        } else if (f) {
          if (ownsData(*f)) refuse("a copy of a function with its own data: " + name);
          f->setLinkage(GlobalValue::AvailableExternallyLinkage);
          f->setComdat(nullptr);
        } else {
          refuse("a variable defined twice: " + name);
        }
      } else if (f && !definition && nounwind && (local || defined.contains(name))) {
        f->addFnAttr(Attribute::NoUnwind);
      }
      if (local) {
        if (!definition) mentioned.insert(name);
        g.setName(name + suffix);
        if (g.getName() != name + suffix) refuse("a name clash: " + name);
        if (g.hasLocalLinkage()) g.setLinkage(GlobalValue::ExternalLinkage);
        g.setVisibility(GlobalValue::HiddenVisibility);
        g.setDSOLocal(true);
        original[&g] = std::move(name);
      }
    }
    return small;
  }

  // Only clang can supply functions that it emits on demand.
  bool canCopyLate(const Function &f) const {
    bool ok = true;
    eachGlobal(f, [&](const GlobalValue &g) {
      StringRef name = g.getName();
      name.consume_back(suffix);
      if (isa<Function>(g) ? g.hasLocalLinkage() || early.contains(name) : !isa<GlobalVariable>(g)) ok = false;
    });
    return ok;
  }

  void close(bool last) {
    gen->HandleTranslationUnit(ci.getASTContext());  // emits what was delayed, and the module's metadata
    auto c = std::make_unique<Chunk>();
    c->module = std::unique_ptr<Module>(gen->ReleaseModule());
    if (!c->module) return refuse("no module");
    auto small = settle(*c->module, c->original);
    c->largest = std::move(largest);
    c->weight = weight;
    c->context = std::move(context);
    std::vector<std::string> names;
    for (clang::FunctionDecl *f : small) {
      std::string name = (f->getName() + suffix).str();
      if (late && canCopyLate(*c->module->getFunction(name))) {
        names.push_back(std::move(name));
        continue;
      }
      offered.push_back(f);
      early.insert(f->getName());
    }
    if (last)  // no object may be left with a name that nobody defines
      for (auto &n : mentioned)
        if (!defined.contains(n.getKey())) refuse("a static name that no chunk defines: " + n.getKey().str());
    c->number = chunks;
    if (late) late->add(c->module.get(), std::move(names));
    // The old generator holds handles into the module: it must go before another thread touches the module.
    if (last) {
      gen.reset();
    } else {
      open();
      gen->Initialize(ci.getASTContext());
      for (clang::FunctionDecl *f : offered) gen->HandleTopLevelDecl(clang::DeclGroupRef(f));
    }
    weight = 0, top = 0;
    largest.clear();
    bodies.clear();
    markedUsed.clear();
    ++chunks;
    c->ready = Clock::now();
    if (problem.empty()) emit(std::move(c));
  }
};

struct StreamAction : clang::ASTFrontendAction {
  std::string suffix;
  LateCopies *late = nullptr;
  std::function<void(std::unique_ptr<Chunk>)> emit;
  StreamConsumer *consumer = nullptr;
  std::string problem;
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &ci, StringRef file) override {
    auto c = std::make_unique<StreamConsumer>(ci, file, suffix, late, emit);
    consumer = c.get();
    return c;
  }
  void EndSourceFileAction() override {
    if (consumer) problem = consumer->problem;
  }
};
