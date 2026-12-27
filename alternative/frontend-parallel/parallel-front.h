// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Parallel front end for one C file (--warp-parallel-frontend). Included once, by clang-warp.cpp.
//
//   1. scan:    clang parses the file with every function body skipped, and notes the tokens of each body: its size,
//               the identifiers it mentions, and whether it holds "static" or a pragma.
//   2. plan:    functions go to partitions; each partition also imports small callees for inlining. Every variable
//               and function has one owner. A local ("static") name that may be mentioned outside its owner's
//               partition becomes a hidden symbol with a unique name.
//   3. workers: each partition parses the whole file again, but only the bodies it owns or imports, makes IR in its
//               own LLVMContext, corrects the linkage, and goes on to optimization.
//
// The scan sees tokens, not meaning, so "mentions" is a superset of the real references. Each worker then checks
// its IR against the plan. Anything unexpected makes the whole file go back to the serial front end.

#pragma once

struct FrontFunction {
  std::string name;
  uint32_t tokens = 0;
  std::vector<unsigned> functions, vars, callees, addressed;  // indices of mentioned file-scope names
  bool isStatic = false, holdsStatic = false, forceInline = false, everywhere = false, noImport = false, ctor = false;
};
struct FrontVar {
  std::string name;
  bool isStatic = false;
  std::vector<unsigned> functions, vars;  // mentioned by the initializer
};

struct Diagnostic {
  unsigned function;  // functions seen before it
  bool inBody, error;
  std::string text;
};

struct FrontPlan {
  std::vector<FrontFunction> functions;
  std::vector<FrontVar> vars;
  StringMap<unsigned> functionId, varId;
  unsigned nparts = 1;
  std::vector<unsigned> functionOwner, varOwner;
  std::vector<uint8_t> functionShared, varShared;  // local names that other partitions may mention
  std::vector<uint8_t> functionNeeded;             // ... and may call: the owner must emit it
  std::vector<std::vector<uint8_t>> parse;         // [partition][function]: 0 skip, 1 own, 2 import, 3 everywhere
  std::vector<uint64_t> weight;
  std::vector<std::string> largest;
  std::string suffix;
};

// ---------------------------------------------------------------- diagnostics

// Each diagnostic must appear once: file-scope ones come from the scan, those in a body from the body's owner.
class FrontDiagnostics : public clang::DiagnosticConsumer {
  std::string buffer;
  raw_string_ostream os{buffer};
  std::unique_ptr<clang::TextDiagnosticPrinter> printer;
  bool keeping = false;

public:
  std::vector<Diagnostic> found;
  unsigned seen = 0;       // functions seen so far
  bool inBody = false;     // parsing a body
  bool wantBody = false;   // ... that this partition owns
  bool wantFile = false;   // file scope is ours (the scan)

  // Uses the options of the command line: colours, option names.
  void format(clang::DiagnosticOptions *o) { printer = std::make_unique<clang::TextDiagnosticPrinter>(os, o); }
  void BeginSourceFile(const clang::LangOptions &l, const clang::Preprocessor *p) override {
    printer->BeginSourceFile(l, p);
  }
  void EndSourceFile() override { printer->EndSourceFile(); }

  // These need the whole file to be true: a partition sees only its own bodies.
  static bool needsWholeFile(unsigned id) {
    using namespace clang::diag;
    return id == warn_unused_function || id == warn_unused_member_function || id == warn_unneeded_internal_decl
        || id == warn_unneeded_static_internal_decl || id == warn_unused_const_variable
        || id == warn_undefined_internal || id == ext_undefined_internal_type;
  }
  void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic &info) override {
    clang::DiagnosticConsumer::HandleDiagnostic(level, info);
    bool error = level >= clang::DiagnosticsEngine::Error;
    if (level != clang::DiagnosticsEngine::Note) {
      keeping = inBody ? wantBody : wantFile;
      if (needsWholeFile(info.getID())) keeping = false;
      if (info.getID() == clang::diag::warn_unused_variable && !inBody) keeping = false;
      if (error) keeping = true;  // never lose an error: duplicates are removed later
    }
    if (!keeping) return;
    buffer.clear();
    printer->HandleDiagnostic(level, info);
    os.flush();
    if (level == clang::DiagnosticsEngine::Note && !found.empty()) found.back().text += buffer;
    else found.push_back({seen, inBody, error, buffer});
  }
};

// ---------------------------------------------------------------- scan

struct FrontScan {
  FrontPlan &plan;
  FrontDiagnostics &diags;
  std::string unsupported;  // why this file needs the serial front end

  enum Use { Named, Called, Addressed };  // Called: followed by "("; Addressed: not
  std::vector<std::vector<std::pair<const clang::IdentifierInfo *, Use>>> mentions;
  DenseMap<const clang::IdentifierInfo *, unsigned> lastSeen;                          // dedupe within one body
  int body = -1;
  unsigned depth = 0;
  const clang::IdentifierInfo *previous = nullptr;
  DenseMap<const clang::VarDecl *, unsigned> varOf;
  std::vector<const clang::VarDecl *> varDecls;

  FrontScan(FrontPlan &p, FrontDiagnostics &d) : plan(p), diags(d) {}
  void refuse(const char *why) {
    if (unsupported.empty()) unsupported = why;
  }
  void token(const clang::Token &t) {
    if (body < 0 || t.isAnnotation()) return;
    FrontFunction &f = plan.functions[unsigned(body)];
    ++f.tokens;
    if (previous) {
      mentions.back().push_back({previous, t.is(clang::tok::l_paren) ? Called : Addressed});
      previous = nullptr;
    }
    if (t.is(clang::tok::l_brace)) ++depth;
    else if (t.is(clang::tok::r_brace)) {
      if (--depth == 0) body = -1, diags.inBody = false;
    } else if (t.is(clang::tok::kw_static) || t.is(clang::tok::kw__Thread_local) || t.is(clang::tok::kw___thread)) {
      f.holdsStatic = true;
    } else if (const clang::IdentifierInfo *id = t.getIdentifierInfo(); id && t.is(clang::tok::identifier)) {
      previous = id;
      auto [it, fresh] = lastSeen.try_emplace(id, unsigned(body));
      if (fresh || it->second != unsigned(body)) {
        it->second = unsigned(body);
        mentions.back().push_back({id, Named});
      }
    }
  }
  static bool sharedAttrs(const clang::Decl *d) {
    return d->hasAttr<clang::AliasAttr>() || d->hasAttr<clang::IFuncAttr>() || d->hasAttr<clang::WeakRefAttr>();
  }
  void function(const clang::FunctionDecl *f) {
    using namespace clang;
    FrontFunction x;
    x.name = f->getName().str();
    x.isStatic = f->getStorageClass() == SC_Static || f->getFormalLinkage() == Linkage::Internal;
    x.forceInline = f->hasAttr<AlwaysInlineAttr>();
    x.everywhere = !x.isStatic && f->isInlined();
    x.ctor = f->hasAttr<ConstructorAttr>() || f->hasAttr<DestructorAttr>();
    x.noImport = f->hasAttr<NoInlineAttr>() || f->hasAttr<OptimizeNoneAttr>() || f->hasAttr<NakedAttr>()
              || f->hasAttr<UsedAttr>() || f->hasAttr<RetainAttr>() || f->hasAttr<WeakAttr>()
              || f->hasAttr<SectionAttr>() || x.ctor || f->isVariadic() || f->hasAttr<ReturnsTwiceAttr>();
    if (sharedAttrs(f)) refuse("an alias or ifunc");
    if (x.isStatic && f->hasAttr<AsmLabelAttr>()) refuse("a renamed static function");
    if (f->hasAttr<CPUSpecificAttr>() || f->hasAttr<CPUDispatchAttr>() || f->hasAttr<TargetClonesAttr>())
      refuse("function multiversioning");
    if (!plan.functionId.try_emplace(x.name, unsigned(plan.functions.size())).second)
      refuse("a function defined twice");  // gnu inline and its external definition
    body = int(plan.functions.size());
    depth = 1;
    previous = nullptr;
    plan.functions.push_back(std::move(x));
    mentions.emplace_back();
    ++diags.seen;
    diags.inBody = true;
  }
  void variable(const clang::VarDecl *v) {
    using namespace clang;
    if (v->hasAttr<UsedAttr>() || v->hasAttr<RetainAttr>()) refuse("a variable that must be kept");
    if (sharedAttrs(v)) refuse("an alias");
    if (v->getStorageClass() == SC_Register) refuse("a global register variable");
    bool isStatic = v->getFormalLinkage() == Linkage::Internal;
    if (isStatic && v->hasAttr<AsmLabelAttr>()) refuse("a renamed static variable");
    if (!isStatic && v->hasExternalStorage() && !v->hasInit()) return;  // a declaration
    auto [it, fresh] = varOf.try_emplace(v->getCanonicalDecl(), unsigned(plan.vars.size()));
    if (fresh) {
      plan.varId[v->getName()] = it->second;
      plan.vars.push_back({v->getName().str(), isStatic, {}, {}});
      varDecls.push_back(v);
    } else if (v->hasInit()) {
      varDecls[it->second] = v;
    }
  }

  // Everything named by an initializer, compound literals and nested expressions included.
  void initializer(unsigned k) {
    struct Visitor : clang::RecursiveASTVisitor<Visitor> {
      FrontPlan &p;
      FrontVar &v;
      Visitor(FrontPlan &p, FrontVar &v) : p(p), v(v) {}
      bool VisitDeclRefExpr(clang::DeclRefExpr *e) {
        const clang::ValueDecl *d = e->getDecl();
        if (!d->getIdentifier()) return true;
        if (isa<clang::FunctionDecl>(d)) {
          if (auto it = p.functionId.find(d->getName()); it != p.functionId.end()) v.functions.push_back(it->second);
        } else if (isa<clang::VarDecl>(d)) {
          if (auto it = p.varId.find(d->getName()); it != p.varId.end()) v.vars.push_back(it->second);
        }
        return true;
      }
    };
    if (const clang::Expr *e = varDecls[k]->getInit())
      Visitor(plan, plan.vars[k]).TraverseStmt(const_cast<clang::Expr *>(e));
  }

  void finish() {
    for (unsigned k = 0; k < varDecls.size(); ++k) initializer(k);
    for (unsigned i = 0; i < mentions.size(); ++i) {
      FrontFunction &f = plan.functions[i];
      for (auto [id, use] : mentions[i]) {
        StringRef n = id->getName();
        if (auto it = plan.functionId.find(n); it != plan.functionId.end())
          (use == Named ? f.functions : use == Called ? f.callees : f.addressed).push_back(it->second);
        else if (auto v = plan.varId.find(n); v != plan.varId.end() && use == Named) f.vars.push_back(v->second);
      }
    }
  }
};

struct ScanConsumer : clang::ASTConsumer {
  FrontScan &s;
  explicit ScanConsumer(FrontScan &s) : s(s) {}
  bool shouldSkipFunctionBody(clang::Decl *d) override {
    s.function(d->getAsFunction());
    return true;
  }
  bool HandleTopLevelDecl(clang::DeclGroupRef g) override {
    for (clang::Decl *d : g) {
      if (auto *v = dyn_cast<clang::VarDecl>(d)) s.variable(v);
      else if (auto *f = dyn_cast<clang::FunctionDecl>(d)) {
        if (s.sharedAttrs(f)) s.refuse("an alias or ifunc");
      } else if (isa<clang::FileScopeAsmDecl>(d)) s.refuse("file-scope assembly");
      else if (isa<clang::PragmaCommentDecl>(d)) s.refuse("a pragma comment");
    }
    return true;
  }
  void HandleTranslationUnit(clang::ASTContext &) override { s.finish(); }
};

struct ScanPragmas : clang::PPCallbacks {
  FrontScan &s;
  const clang::Preprocessor &pp;
  ScanPragmas(FrontScan &s, const clang::Preprocessor &pp) : s(s), pp(pp) {}
  void PragmaDirective(clang::SourceLocation loc, clang::PragmaIntroducerKind) override {
    // Only the name after "#pragma" tells whether the effect ends with the function.
    SmallString<64> text;
    const clang::SourceManager &sm = pp.getSourceManager();
    clang::SourceLocation at = sm.getSpellingLoc(loc);
    bool bad = false;
    StringRef buf = sm.getBufferData(sm.getFileID(at), &bad);
    StringRef line = bad ? "" : buf.substr(sm.getFileOffset(at)).take_until([](char c) { return c == '\n'; });
    if (line.contains("weak") || line.contains("redefine_extname")) s.refuse("a pragma that renames symbols");
    if (s.body < 0) return;
    bool local = line.contains("diagnostic") || line.contains("unroll") || line.contains("clang loop")
              || line.contains("ivdep") || line.contains("STDC");
    if (!local) s.refuse("a pragma inside a function");
  }
};

struct ScanAction : clang::ASTFrontendAction {
  FrontScan &s;
  explicit ScanAction(FrontScan &s) : s(s) {}
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &ci, StringRef) override {
    ci.getPreprocessor().setTokenWatcher([this](const clang::Token &t) { s.token(t); });
    ci.getPreprocessor().addPPCallbacks(std::make_unique<ScanPragmas>(s, ci.getPreprocessor()));
    return std::make_unique<ScanConsumer>(s);
  }
};

// ---------------------------------------------------------------- plan

constexpr double tokensPerInstruction = 2.0;  // unoptimized IR of ordinary C

void planFront(FrontPlan &p) {
  unsigned n = unsigned(p.functions.size()), nv = unsigned(p.vars.size());
  uint64_t target = uint64_t(double(opts.partWeight) * tokensPerInstruction), total = 0;
  double importLimit = opts.importLimit * tokensPerInstruction;
  for (auto &f : p.functions) total += f.tokens;
  p.nparts = unsigned(std::clamp<uint64_t>((total + target / 2) / target, 1, 128));
  target = total / p.nparts + 1;

  std::vector<unsigned> parent(n);
  std::vector<uint64_t> gw(n);
  for (unsigned i = 0; i < n; ++i) parent[i] = i, gw[i] = p.functions[i].tokens;
  std::function<unsigned(unsigned)> find = [&](unsigned x) {
    while (parent[x] != x) x = parent[x] = parent[parent[x]];
    return x;
  };
  auto join = [&](unsigned a, unsigned b) {
    a = find(a), b = find(b);
    if (a == b) return;
    if (a > b) std::swap(a, b);
    parent[b] = a, gw[a] += gw[b];
  };
  // Constructors of equal priority run in the order of the object files: keep them together, in source order.
  int ctor = -1;
  for (unsigned i = 0; i < n; ++i)
    if (p.functions[i].ctor) ctor < 0 ? void(ctor = int(i)) : join(unsigned(ctor), i);
  std::vector<int> user(n, -1);
  std::vector<uint32_t> uses(n, 0);
  for (unsigned i = 0; i < n; ++i)
    for (unsigned r : p.functions[i].functions)
      if (r != i) ++uses[r], user[r] = int(i);
  for (auto &v : p.vars)
    for (unsigned r : v.functions) uses[r] += 2;
  for (unsigned i = 0; i < n; ++i) {
    if (!p.functions[i].isStatic || uses[i] != 1) continue;
    unsigned a = find(i), b = find(unsigned(user[i]));
    if (a != b && (gw[a] <= opts.followLimit * tokensPerInstruction || gw[a] + gw[b] <= target / 2)) join(a, b);
  }
  std::vector<int> part(n, -1);
  int cur = 0, next = 0;
  uint64_t acc = 0;
  p.functionOwner.assign(n, 0);
  for (unsigned i = 0; i < n; ++i) {
    unsigned g = find(i);
    if (part[g] < 0) {
      if (gw[g] > target / 2) part[g] = ++next;
      else {
        if (acc && acc + gw[g] / 2 > target) cur = ++next, acc = 0;
        acc += gw[g];
        part[g] = cur;
      }
    }
    p.functionOwner[i] = unsigned(part[g]);
  }
  p.nparts = unsigned(next) + 1;
  p.weight.assign(p.nparts, 0);
  p.largest.resize(p.nparts);
  std::vector<uint32_t> top(p.nparts, 0);
  for (unsigned i = 0; i < n; ++i) {
    unsigned k = p.functionOwner[i];
    p.weight[k] += p.functions[i].tokens;
    if (p.functions[i].tokens > top[k]) top[k] = p.functions[i].tokens, p.largest[k] = p.functions[i].name;
  }

  // Variables: external ones in partition 0, local ones with their first user.
  std::vector<int> vo(nv, -1);
  for (unsigned i = 0; i < n; ++i)
    for (unsigned v : p.functions[i].vars)
      if (vo[v] < 0) vo[v] = int(p.functionOwner[i]);
  for (unsigned v = 0; v < nv; ++v)
    if (!p.vars[v].isStatic) vo[v] = 0;
  for (bool more = true; more;) {
    more = false;
    for (unsigned v = 0; v < nv; ++v)
      if (vo[v] >= 0)
        for (unsigned r : p.vars[v].vars)
          if (vo[r] < 0) vo[r] = vo[v], more = true;
  }
  p.varOwner.resize(nv);
  for (unsigned v = 0; v < nv; ++v) p.varOwner[v] = unsigned(std::max(vo[v], 0));

  p.functionShared.assign(n, 0);
  p.varShared.assign(nv, 0);
  p.functionNeeded.assign(n, 0);
  p.parse.assign(p.nparts, std::vector<uint8_t>(n, 0));
  for (unsigned k = 0; k < p.nparts; ++k) {
    auto &parse = p.parse[k];
    std::vector<std::pair<unsigned, double>> work;
    std::vector<double> best(n, 0);
    for (unsigned i = 0; i < n; ++i) {
      if (p.functions[i].everywhere) parse[i] = 3;
      else if (p.functionOwner[i] == k) parse[i] = 1;
      if (parse[i]) work.push_back({i, importLimit});
    }
    while (!work.empty()) {
      auto [i, limit] = work.back();
      work.pop_back();
      for (unsigned c : p.functions[i].callees) {
        const FrontFunction &f = p.functions[c];
        if (parse[c] == 1 || parse[c] == 3 || f.noImport || f.holdsStatic) continue;
        if ((f.tokens > limit && !f.forceInline) || best[c] >= limit) continue;
        best[c] = limit;
        parse[c] = 2;
        work.push_back({c, limit * 0.7});
      }
    }
    auto mention = [&](const std::vector<unsigned> &fs, const std::vector<unsigned> &vs) {
      for (unsigned f : fs) {
        if (p.functionOwner[f] == k) continue;
        p.functionShared[f] = 1;
        // An imported always_inline function disappears into its callers, as in the headers of SIMD intrinsics.
        if (parse[f] != 2 || !p.functions[f].forceInline) p.functionNeeded[f] = 1;
      }
      for (unsigned v : vs) p.varShared[v] |= p.varOwner[v] != k;
    };
    for (unsigned i = 0; i < n; ++i) {
      if (parse[i]) {
        mention(p.functions[i].functions, p.functions[i].vars);
        for (unsigned f : p.functions[i].addressed) p.functionNeeded[f] |= p.functionOwner[f] != k;
      }
      if (parse[i] == 2) p.functionShared[i] = 1;
    }
    for (unsigned v = 0; v < nv; ++v)
      if (p.varOwner[v] == k) {
        mention(p.vars[v].functions, p.vars[v].vars);
        for (unsigned f : p.vars[v].functions) p.functionNeeded[f] |= p.functionOwner[f] != k;
      }
  }
}

// ---------------------------------------------------------------- worker

// Forwards everything to clang's IR generator, but decides which bodies are parsed.
struct WorkerConsumer : clang::ASTConsumer {
  const FrontPlan &p;
  unsigned k;
  FrontDiagnostics &diags;
  std::unique_ptr<clang::CodeGenerator> gen;
  std::vector<clang::FunctionDecl *> decls;
  std::vector<clang::VarDecl *> vars;
  std::string &problem;

  WorkerConsumer(const FrontPlan &p, unsigned k, FrontDiagnostics &d, clang::CodeGenerator *g, std::string &problem)
      : p(p), k(k), diags(d), gen(g), vars(p.vars.size(), nullptr), problem(problem) {}

  bool shouldSkipFunctionBody(clang::Decl *d) override {
    clang::FunctionDecl *f = d->getAsFunction();
    unsigned i = unsigned(decls.size());
    decls.push_back(f);
    if (i >= p.functions.size() || p.functions[i].name != f->getName()) {
      problem = "the second parse found other functions";
      return true;
    }
    ++diags.seen;
    diags.wantBody = p.functionOwner[i] == k;
    diags.inBody = p.parse[k][i] != 0;
    return p.parse[k][i] == 0;
  }
  void Initialize(clang::ASTContext &c) override { gen->Initialize(c); }
  bool HandleTopLevelDecl(clang::DeclGroupRef g) override {
    diags.inBody = false;
    for (clang::Decl *d : g)
      if (auto *v = dyn_cast<clang::VarDecl>(d))
        if (auto it = p.varId.find(v->getName()); it != p.varId.end()) vars[it->second] = v;
    return gen->HandleTopLevelDecl(g);
  }
  void HandleInlineFunctionDefinition(clang::FunctionDecl *f) override { gen->HandleInlineFunctionDefinition(f); }
  void HandleInterestingDecl(clang::DeclGroupRef g) override { HandleTopLevelDecl(g); }
  void HandleTagDeclDefinition(clang::TagDecl *t) override { gen->HandleTagDeclDefinition(t); }
  void HandleTagDeclRequiredDefinition(const clang::TagDecl *t) override { gen->HandleTagDeclRequiredDefinition(t); }
  void CompleteTentativeDefinition(clang::VarDecl *v) override { gen->CompleteTentativeDefinition(v); }
  void CompleteExternalDeclaration(clang::VarDecl *v) override { gen->CompleteExternalDeclaration(v); }
  void HandleTranslationUnit(clang::ASTContext &c) override {
    // clang emits local definitions only when it sees a use. Other partitions may hold the only one.
    if (problem.empty() && decls.size() == p.functions.size()) {
      for (unsigned i = 0; i < decls.size(); ++i)
        if (p.functions[i].isStatic && p.functionNeeded[i] && p.functionOwner[i] == k)
          gen->GetAddrOfGlobal(clang::GlobalDecl(decls[i]), false);
      for (unsigned v = 0; v < vars.size(); ++v)
        if (vars[v] && p.vars[v].isStatic && p.varShared[v] && p.varOwner[v] == k)
          gen->GetAddrOfGlobal(clang::GlobalDecl(vars[v]), false);
    } else if (problem.empty()) {
      problem = "the second parse found fewer functions";
    }
    gen->HandleTranslationUnit(c);
  }
};

struct WorkerAction : clang::ASTFrontendAction {
  const FrontPlan &p;
  unsigned k;
  FrontDiagnostics &diags;
  LLVMContext &ctx;
  std::string &problem;
  std::unique_ptr<Module> module;
  WorkerConsumer *consumer = nullptr;
  WorkerAction(const FrontPlan &p, unsigned k, FrontDiagnostics &d, LLVMContext &c, std::string &problem)
      : p(p), k(k), diags(d), ctx(c), problem(problem) {}
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &ci, StringRef file) override {
    auto *g = clang::CreateLLVMCodeGen(ci.getDiagnostics(), file, &ci.getVirtualFileSystem(),
                                       ci.getHeaderSearchOpts(), ci.getPreprocessorOpts(), ci.getCodeGenOpts(), ctx);
    auto c = std::make_unique<WorkerConsumer>(p, k, diags, g, problem);
    consumer = c.get();
    return c;
  }
  void EndSourceFileAction() override {
    if (consumer) module.reset(consumer->gen->ReleaseModule());
  }
};

using NameMap = DenseMap<const GlobalValue *, std::string>;  // promoted symbol -> name in the source

// Gives every symbol the linkage the plan needs, and checks that nothing is defined twice or left out.
std::string correctLinkage(Module &m, const FrontPlan &p, unsigned k, bool nounwind, NameMap &original) {
  auto hide = [&](GlobalValue &g) {
    std::string old = g.getName().str();
    g.setName(old + p.suffix);
    if (g.getName() != old + p.suffix) return false;
    original[&g] = std::move(old);
    if (g.hasLocalLinkage()) g.setLinkage(GlobalValue::ExternalLinkage);
    g.setVisibility(GlobalValue::HiddenVisibility);
    g.setDSOLocal(true);
    return true;
  };
  // Drop what other partitions define first, so that only real uses are left.
  for (GlobalVariable &g : m.globals()) {
    auto it = p.varId.find(g.getName());
    if (it == p.varId.end() || p.varOwner[it->second] == k || !g.hasInitializer()) continue;
    g.setInitializer(nullptr);
    g.setLinkage(GlobalValue::ExternalLinkage);
    g.setComdat(nullptr);
    g.clearMetadata();
  }
  for (GlobalVariable &g : make_early_inc_range(m.globals())) {
    g.removeDeadConstantUsers();
    if (g.use_empty() && !g.hasInitializer()) g.eraseFromParent();
  }
  for (Function &f : make_early_inc_range(m)) {
    if (f.isIntrinsic()) continue;
    f.removeDeadConstantUsers();
    if (f.isDeclaration() && f.use_empty()) {
      f.eraseFromParent();
      continue;
    }
    auto it = p.functionId.find(f.getName());
    if (it == p.functionId.end()) {
      if (!f.isDeclaration()) return "an unplanned function: " + f.getName().str();
      continue;
    }
    unsigned i = it->second, parse = p.parse[k][i];
    const FrontFunction &x = p.functions[i];
    bool own = p.functionOwner[i] == k;
    if (!f.isDeclaration()) {
      if (!parse) return "a body that should have been skipped: " + x.name;
      if (parse == 2 || (parse == 3 && !own && !f.hasAvailableExternallyLinkage())) {
        f.setLinkage(GlobalValue::AvailableExternallyLinkage);
        f.setComdat(nullptr);
      }
    } else {
      if (own && x.isStatic) return "a static function without its body: " + x.name;
      if (nounwind) f.addFnAttr(Attribute::NoUnwind);
    }
    if (x.isStatic) {
      if (p.functionShared[i]) {
        if (!hide(f)) return "a name clash: " + x.name;
      } else if (!own) {
        return "a hidden use of a static function: " + x.name;
      }
    }
  }
  for (GlobalVariable &g : m.globals()) {
    auto it = p.varId.find(g.getName());
    if (it == p.varId.end()) {
      if (g.hasInitializer() && !g.hasLocalLinkage() && !g.hasAppendingLinkage() && !g.hasAvailableExternallyLinkage())
        return "an unplanned variable: " + g.getName().str();
      continue;
    }
    unsigned v = it->second;
    bool own = p.varOwner[v] == k;
    if (!g.hasInitializer() && own && !g.hasAvailableExternallyLinkage()) {
      return "a variable without its definition: " + p.vars[v].name;
    }
    if (p.vars[v].isStatic) {
      if (p.varShared[v]) {
        if (!hide(g)) return "a name clash: " + p.vars[v].name;
      } else if (!own) {
        return "a hidden use of a static variable: " + p.vars[v].name;
      }
    }
  }
  // An imported body must not bring its own copy of data that has identity.
  for (Function &f : m) {
    if (f.isDeclaration() || !f.hasAvailableExternallyLinkage()) continue;
    DenseSet<const Constant *> seen;
    SmallVector<const Constant *, 16> work;
    for (const Instruction &in : instructions(f))
      for (const Use &u : in.operands())
        if (auto *c = dyn_cast<Constant>(u.get())) work.push_back(c);
    while (!work.empty()) {
      const Constant *c = work.pop_back_val();
      if (!seen.insert(c).second) continue;
      if (auto *g = dyn_cast<GlobalVariable>(c)) {
        if (g->hasLocalLinkage() && !(g->isConstant() && g->hasGlobalUnnamedAddr()))
          return "an imported function with its own data: " + f.getName().str();
        continue;
      }
      if (isa<GlobalValue>(c) || isa<BlockAddress>(c)) continue;
      for (const Use &u : c->operands())
        if (auto *o = dyn_cast<Constant>(u.get())) work.push_back(o);
    }
  }
  return "";
}

// ---------------------------------------------------------------- IR comparison (--warp-check-ir)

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
        if (e->isCompare()) h = mix(h, e->getPredicate());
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
