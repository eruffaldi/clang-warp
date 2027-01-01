// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// clang-warp: a one-process, partition-parallel C/C++ compiler driver built on clang, LLVM and lld.
//
// Pipeline for each source file:
//   1. clang front end -> unoptimized IR (one LLVMContext per file, files in parallel)
//   2. planning: group functions into partitions, choose small callees to import, promote shared locals
//   3. the module is serialized to memory once; every partition reads it lazily in its own LLVMContext,
//      materializes only its functions and imports, then inlines, optimizes and generates code
//   4. lld runs in the same process and reads the objects from memory (memfd)
//
// The partition count depends on the program, not on -j, so the output does not depend on the thread count.
// Anything the driver does not understand is handed to the stock clang.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <cpuid.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>
#include <semaphore.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "clang/AST/Attr.h"
#include "clang/Lex/PPCallbacks.h"
#include "clang/Lex/PreprocessorOptions.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Basic/TargetInfo.h"
#include "clang/CodeGen/CodeGenAction.h"
#include "clang/CodeGen/ModuleBuilder.h"
#include "clang/Driver/Compilation.h"
#include "clang/Driver/Driver.h"
#include "clang/Driver/Tool.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "lld/Common/Driver.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/EquivalenceClasses.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Linker/IRMover.h"
#include "llvm/Linker/Linker.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/SHA1.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/xxhash.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include "llvm/Transforms/Utils/ValueMapper.h"

LLD_HAS_DRIVER(elf)
#ifdef CLANG_WARP_PROFILE
extern "C" int __llvm_profile_write_file(void);
#endif

using namespace llvm;

#include "llvm-version.h"

namespace {

// ---------------------------------------------------------------- options and timing

enum class Pipeline { Fast, Balanced, Full };

struct Config {
  unsigned jobs = 0;
  Pipeline pipeline = Pipeline::Balanced;
  bool pipelineSet = false;
  bool time = false, verify = false;
  bool stream = false, checkIr = false;
  bool advise = false;  // say which options suit the command, and compile nothing
  bool adviseRow = false;  // in the form that bench/evaluate.sh reads
  bool layers = false;  // C++ files that start alike share the reading of that start
  bool whole = false;  // all files of the command as one program
  bool frontCore = false, lateCopies = false;  // experiments
  uint64_t chunkWeight = 4000;  // the same for --warp-stream: smaller, so that the last chunk ends soon
  uint64_t partWeight = 14000;  // IR instructions per partition, before optimization
  unsigned importLimit = 60;    // largest callee imported from another partition, same unit
  bool importSet = false;
  unsigned followLimit = 60;    // largest local callee that joins its only caller when that is huge
} opts;

using Clock = std::chrono::steady_clock;
double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

struct Stats {
  std::mutex m;
  double merge = 0;
  double front = 0, plan = 0, write = 0, read = 0, opt = 0, codegen = 0, longest = 0;
  std::string longestName;  // largest function of the slowest partition
  uint64_t insts = 0, imported = 0;
  unsigned parts = 0, promoted = 0;
  std::set<std::string> notes;  // why files were not streamed
  std::vector<std::string> trace;
  void add(double &slot, double v) {
    std::lock_guard<std::mutex> l(m);
    slot += v;
  }
} stats;

// ---------------------------------------------------------------- thread pool (large stacks for clang)

class Pool {
  std::mutex m;
  std::condition_variable wake, idle;
  std::deque<std::function<void()>> front;  // front ends start before partitions
  std::multimap<uint64_t, std::function<void()>, std::greater<>> back;  // partitions, heaviest first
  unsigned running = 0;
  bool stop = false;
  std::vector<pthread_t> threads;

  static void *entry(void *self) {
    static_cast<Pool *>(self)->loop();
    return nullptr;
  }
  void loop() {
    std::unique_lock<std::mutex> l(m);
    for (;;) {
      wake.wait(l, [&] { return stop || !front.empty() || !back.empty(); });
      if (front.empty() && back.empty()) return;
      std::function<void()> job;
      if (!front.empty()) {
        job = std::move(front.front());
        front.pop_front();
      } else {
        job = std::move(back.begin()->second);
        back.erase(back.begin());
      }
      ++running;
      l.unlock();
      if (around) around(job);
      else job();
      l.lock();
      --running;
      if (!running && front.empty() && back.empty()) idle.notify_all();
    }
  }

public:
  void (*around)(const std::function<void()> &) = nullptr;  // runs a job, if set
  // Work outside the pool that will add jobs.
  void hold() {
    std::lock_guard<std::mutex> l(m);
    ++running;
  }
  void release() {
    std::lock_guard<std::mutex> l(m);
    if (!--running && front.empty() && back.empty()) idle.notify_all();
  }
  explicit Pool(unsigned n) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, size_t(256) << 20);
    for (unsigned i = 0; i < n; ++i) {
      pthread_t t;
      if (pthread_create(&t, &a, entry, this) == 0) threads.push_back(t);
    }
    if (threads.empty()) report_fatal_error("clang-warp: cannot create threads");
  }
  ~Pool() {
    {
      std::lock_guard<std::mutex> l(m);
      stop = true;
    }
    wake.notify_all();
    for (pthread_t t : threads) pthread_join(t, nullptr);
  }
  void addFrontEnd(std::function<void()> f) {
    {
      std::lock_guard<std::mutex> l(m);
      front.push_back(std::move(f));
    }
    wake.notify_one();
  }
  void addPartition(uint64_t weight, std::function<void()> f) {
    {
      std::lock_guard<std::mutex> l(m);
      back.emplace(weight, std::move(f));
    }
    wake.notify_one();
  }
  ArrayRef<pthread_t> all() const { return threads; }
  void wait() {
    std::unique_lock<std::mutex> l(m);
    idle.wait(l, [&] { return !running && front.empty() && back.empty(); });
  }
};

// ---------------------------------------------------------------- planning

// Every global value is known by its position in the module (functions, variables, aliases). The bitcode
// reader keeps that order, so a plan made on the original module applies to each lazily read copy.
enum Role : uint8_t { Drop, Own, Import, Copy };

struct Plan {
  unsigned nparts = 1;
  std::vector<std::vector<uint8_t>> role;  // [partition][global]
  std::vector<uint64_t> weight;            // [partition]: the heaviest start first
  std::vector<std::string> largest;        // [partition]: name of its largest function, for --warp-time
  bool single = false;
};

std::vector<GlobalValue *> allGlobals(Module &m) {
  std::vector<GlobalValue *> v;
  for (Function &f : m) v.push_back(&f);
  for (GlobalVariable &g : m.globals()) v.push_back(&g);
  for (GlobalAlias &a : m.aliases()) v.push_back(&a);
  return v;
}

struct Planner {
  Module &m;
  std::vector<GlobalValue *> gv;
  DenseMap<const GlobalValue *, unsigned> id;
  std::vector<std::vector<unsigned>> refs;     // globals a definition mentions
  std::vector<std::vector<unsigned>> callees;  // direct calls
  std::vector<uint32_t> weight;
  std::vector<uint8_t> pinned;  // body holds an address-taken block: never import

  explicit Planner(Module &mod) : m(mod), gv(allGlobals(mod)) {
    for (unsigned i = 0; i < gv.size(); ++i) id[gv[i]] = i;
    refs.resize(gv.size());
    callees.resize(gv.size());
    weight.assign(gv.size(), 0);
    pinned.assign(gv.size(), 0);
  }

  void collect(const Constant *c, DenseSet<const Constant *> &seen, std::vector<unsigned> &out) {
    SmallVector<const Constant *, 16> work{c};
    while (!work.empty()) {
      const Constant *x = work.pop_back_val();
      if (!seen.insert(x).second) continue;
      if (auto *g = dyn_cast<GlobalValue>(x)) {
        out.push_back(id.lookup(g));
        continue;
      }
      if (auto *b = dyn_cast<BlockAddress>(x)) {
        unsigned f = id.lookup(b->getFunction());
        pinned[f] = 1;
        out.push_back(f);
        continue;
      }
      for (const Use &u : x->operands())
        if (auto *k = dyn_cast<Constant>(u.get())) work.push_back(k);
    }
  }

  static bool hasBlockAddress(const Constant *c, DenseSet<const Constant *> &seen) {
    if (!seen.insert(c).second || isa<GlobalValue>(c)) return false;
    if (isa<BlockAddress>(c)) return true;
    for (const Use &u : c->operands())
      if (auto *k = dyn_cast<Constant>(u.get()))
        if (hasBlockAddress(k, seen)) return true;
    return false;
  }

  void scan() {
    for (unsigned i = 0; i < gv.size(); ++i) {
      DenseSet<const Constant *> seen;
      if (auto *f = dyn_cast<Function>(gv[i])) {
        if (f->isDeclaration()) continue;
        for (const Use &u : f->operands())  // personality, prefix, prologue
          if (auto *k = dyn_cast<Constant>(u.get())) collect(k, seen, refs[i]);
        for (const Instruction &in : instructions(*f)) {
          if (!in.isDebugOrPseudoInst()) ++weight[i];
          for (const Use &u : in.operands())
            if (auto *k = dyn_cast<Constant>(u.get())) collect(k, seen, refs[i]);
          if (auto *cb = dyn_cast<CallBase>(&in))
            if (const Function *t = cb->getCalledFunction())
              if (!t->isDeclaration()) callees[i].push_back(id.lookup(t));
        }
      } else if (auto *v = dyn_cast<GlobalVariable>(gv[i])) {
        if (v->hasInitializer()) collect(v->getInitializer(), seen, refs[i]);
      } else if (auto *a = dyn_cast<GlobalAlias>(gv[i])) {
        collect(a->getAliasee(), seen, refs[i]);
      }
    }
  }

  static bool isAppending(const GlobalValue *g) { return g->hasAppendingLinkage(); }
  // Private data whose address nobody may compare: each partition can hold its own copy.
  bool copyable(const GlobalValue *g) const {
    auto *v = dyn_cast<GlobalVariable>(g);
    if (!v || !v->hasInitializer() || !v->isConstant() || !v->hasLocalLinkage()) return false;
    if (!v->hasGlobalUnnamedAddr() || v->hasComdat() || v->hasSection() || v->isThreadLocal()) return false;
    DenseSet<const Constant *> seen;
    return !hasBlockAddress(v->getInitializer(), seen);
  }
  bool importable(unsigned i) const {
    auto *f = dyn_cast<Function>(gv[i]);
    if (!f || f->isDeclaration() || pinned[i] || f->isInterposable()) return false;
    if (f->hasFnAttribute(Attribute::NoInline) || f->hasOptNone() || f->isVarArg()) return false;
    if (f->hasFnAttribute(Attribute::Naked) || f->hasSection()) return false;
    return true;
  }

  // Module-level assembly can name any local symbol, so in general it forbids partitions. One form is harmless, and
  // <iostream> has it since GCC 13: ".globl name" for a symbol that is not local here. Each partition repeats it.
  bool divisibleAsm() const {
    SmallVector<StringRef, 4> lines;
    std::string text = moduleAsm(m);
    SplitString(text, lines, "\n;");
    for (StringRef l : lines) {
      l = l.trim();
      if (l.empty()) continue;
      if (!l.consume_front(".globl")) return false;
      if (l.empty() || !isSpace(l.front())) return false;
      l = l.trim();
      if (l.empty() || !all_of(l, [](char ch) { return isAlnum(ch) || ch == '_' || ch == '$' || ch == '.'; })) return false;
      for (const std::string &name : {l.str(), "\1" + l.str()})  // clang marks names given with asm("...")
        if (const GlobalValue *g = m.getNamedValue(name); g && g->hasLocalLinkage()) return false;
    }
    return true;
  }

  Plan run(StringRef uniq) {
    Plan p;
    scan();
    uint64_t total = 0;
    for (uint32_t w : weight) total += w;
    {
      std::lock_guard<std::mutex> l(stats.m);
      stats.insts += total;
    }
    p.nparts = unsigned(std::clamp<uint64_t>((total + opts.partWeight / 2) / opts.partWeight, 1, 128));
    // ifunc resolvers must stay with their users.
    if (p.nparts == 1 || !divisibleAsm() || !m.ifunc_empty()) {
      p.nparts = 1, p.single = true;
      return p;
    }

    // Groups that cannot be split.
    unsigned n = unsigned(gv.size());
    std::vector<unsigned> parent(n);
    for (unsigned i = 0; i < n; ++i) parent[i] = i;
    std::function<unsigned(unsigned)> find = [&](unsigned x) {
      while (parent[x] != x) x = parent[x] = parent[parent[x]];
      return x;
    };
    auto join = [&](unsigned a, unsigned b) {
      a = find(a), b = find(b);
      if (a != b) parent[std::max(a, b)] = std::min(a, b);
    };
    DenseMap<const Comdat *, unsigned> comdats;
    std::optional<unsigned> appending;
    std::vector<uint8_t> copy(n, 0);
    for (unsigned i = 0; i < n; ++i) {
      copy[i] = copyable(gv[i]);
      if (const Comdat *c = gv[i]->getComdat()) {
        auto [it, fresh] = comdats.try_emplace(c, i);
        if (!fresh) join(it->second, i);
      }
      if (auto *a = dyn_cast<GlobalAlias>(gv[i])) {
        if (const GlobalObject *o = a->getAliaseeObject()) join(i, id.lookup(o));
      }
      if (isAppending(gv[i])) {
        if (appending) join(*appending, i);
        else appending = i;
        // llvm.used and friends must see definitions
        if (gv[i]->getName().starts_with("llvm.used") || gv[i]->getName().starts_with("llvm.compiler.used"))
          for (unsigned r : refs[i]) join(i, r);
      }
      if (auto *v = dyn_cast<GlobalVariable>(gv[i]); v && v->hasInitializer()) {
        DenseSet<const Constant *> seen;
        if (hasBlockAddress(v->getInitializer(), seen))
          for (unsigned r : refs[i])
            if (pinned[r]) join(i, r);
      }
      if (isa<Function>(gv[i]))  // a block address used in another function
        for (unsigned r : refs[i])
          if (pinned[r] && r != i) join(i, r);
    }
    // A local function with one caller belongs with that caller, if it is small enough to be inlined there or the
    // group stays small. Without the limit, a huge function (an interpreter loop) would collect a whole call tree
    // and become the partition that everything else waits for.
    std::vector<uint64_t> groupWeight(n, 0);
    for (unsigned i = 0; i < n; ++i) groupWeight[find(i)] += weight[i];
    std::vector<int> user(n, -1);
    std::vector<uint32_t> uses(n, 0);
    for (unsigned i = 0; i < n; ++i)
      for (unsigned r : refs[i]) ++uses[r], user[r] = int(i);
    for (unsigned i = 0; i < n; ++i) {
      if (!gv[i]->hasLocalLinkage() || uses[i] != 1 || !isa<Function>(gv[i]) || !isa<Function>(gv[user[i]])) continue;
      unsigned a = find(i), b = find(unsigned(user[i]));
      if (a == b) continue;
      uint64_t both = groupWeight[a] + groupWeight[b];
      if (groupWeight[a] > opts.followLimit && both > opts.partWeight / 2) continue;
      join(a, b);
      groupWeight[find(a)] = both;
    }

    // Source order keeps neighbours (and their shared static helpers) together.
    std::vector<int> part(n, -1);
    uint64_t target = total / p.nparts + 1, acc = 0;
    int cur = 0, next = 0;
    for (unsigned i = 0; i < n; ++i) {
      unsigned g = find(i);
      if (part[g] < 0) {
        if (groupWeight[g] > target / 2) {  // heavy: a partition of its own
          part[g] = ++next;
        } else {
          if (acc && acc + groupWeight[g] / 2 > target) cur = ++next, acc = 0;
          acc += groupWeight[g];
          part[g] = cur;
        }
      }
      part[i] = part[g];
    }
    // Data has no weight of its own: put it with its first user.
    for (unsigned i = 0; i < n; ++i)
      for (unsigned r : refs[i])
        if (isa<GlobalVariable>(gv[r]) && find(r) == r && groupWeight[r] == 0 && uses[r] == 1 && part[r] != part[i]) {
          bool alone = !gv[r]->hasComdat() && !isAppending(gv[r]);
          if (alone) {
            bool shared = false;
            for (unsigned k = r + 1; k < n && !shared; ++k) shared = parent[k] == r;
            if (!shared) part[r] = part[i];
          }
        }
    p.nparts = unsigned(next) + 1;

    // Roles, imports, and which locals are seen from another partition.
    p.role.assign(p.nparts, std::vector<uint8_t>(n, Drop));
    for (unsigned i = 0; i < n; ++i) {
      if (gv[i]->isDeclaration() || copy[i]) continue;
      if (gv[i]->hasAvailableExternallyLinkage()) continue;
      p.role[part[i]][i] = Own;
    }
    p.largest.resize(p.nparts);
    std::vector<uint32_t> top(p.nparts, 0);
    p.weight.assign(p.nparts, 0);
    for (unsigned i = 0; i < n; ++i) p.weight[part[i]] += weight[i];
    for (unsigned i = 0; i < n; ++i)
      if (weight[i] > top[part[i]]) top[part[i]] = weight[i], p.largest[part[i]] = gv[i]->getName().str();
    std::vector<uint8_t> crossed(n, 0);
    uint64_t imported = 0;
    for (unsigned k = 0; k < p.nparts; ++k) {
      auto &role = p.role[k];
      std::vector<std::pair<unsigned, float>> work;
      std::vector<float> best(n, 0.f);
      for (unsigned i = 0; i < n; ++i)
        if (role[i] == Own) work.push_back({i, float(opts.importLimit)});
      while (!work.empty()) {
        auto [i, limit] = work.back();
        work.pop_back();
        for (unsigned c : callees[i]) {
          bool must = cast<Function>(gv[c])->hasFnAttribute(Attribute::AlwaysInline);
          if (role[c] == Own || !importable(c) || (weight[c] > limit && !must)) continue;
          if (best[c] >= limit) continue;
          best[c] = limit;
          if (role[c] != Import) role[c] = Import, imported += weight[c];
          work.push_back({c, limit * 0.7f});
        }
      }
      // everything the kept bodies mention, through private data copied along
      std::vector<unsigned> scanq;
      std::vector<uint8_t> seen(n, 0);
      for (unsigned i = 0; i < n; ++i)
        if (role[i] != Drop) scanq.push_back(i), seen[i] = 1;
      while (!scanq.empty()) {
        unsigned i = scanq.back();
        scanq.pop_back();
        for (unsigned r : refs[i]) {
          if (role[r] == Own || seen[r]) continue;
          seen[r] = 1;
          if (copy[r]) {
            role[r] = Copy;
            scanq.push_back(r);
          } else {
            crossed[r] = 1;
          }
        }
      }
      for (unsigned i = 0; i < n; ++i)
        if (role[i] == Import) crossed[i] = 1;
    }
    unsigned promoted = 0;
    for (unsigned i = 0; i < n; ++i) {
      if (!crossed[i] || gv[i]->isDeclaration()) continue;
      if (gv[i]->hasLocalLinkage()) {
        gv[i]->setName((gv[i]->hasName() ? gv[i]->getName() : "anon") + ".warp." + uniq + "." + Twine(i));
        gv[i]->setLinkage(GlobalValue::ExternalLinkage);
        gv[i]->setVisibility(GlobalValue::HiddenVisibility);
        gv[i]->setDSOLocal(true);
        ++promoted;
      } else if (gv[i]->hasLinkOnceODRLinkage()) {
        gv[i]->setLinkage(GlobalValue::WeakODRLinkage);  // the owner must emit it
      } else if (gv[i]->hasLinkOnceAnyLinkage()) {
        gv[i]->setLinkage(GlobalValue::WeakAnyLinkage);
      }
    }
    std::lock_guard<std::mutex> l(stats.m);
    stats.promoted += promoted;
    stats.imported += imported;
    return p;
  }
};

// Turns a lazily read copy of the module into partition k.
Error cutPartition(Module &m, const std::vector<uint8_t> &role) {
  std::vector<GlobalValue *> gv = allGlobals(m);
  if (gv.size() != role.size()) return createStringError(inconvertibleErrorCode(), "partition plan does not match");
  for (unsigned i = 0; i < gv.size(); ++i)
    if (auto *f = dyn_cast<Function>(gv[i]); f && (role[i] == Own || role[i] == Import))
      if (Error e = f->materialize()) return e;
  for (unsigned i = 0; i < gv.size(); ++i) {
    if (auto *f = dyn_cast<Function>(gv[i])) {
      if (role[i] == Own || (f->isDeclaration() && !f->isMaterializable())) continue;
      if (role[i] == Import) {
        f->setComdat(nullptr);
        f->setLinkage(GlobalValue::AvailableExternallyLinkage);
      } else {
        f->deleteBody();
        f->setComdat(nullptr);
        f->clearMetadata();
      }
    } else if (auto *v = dyn_cast<GlobalVariable>(gv[i])) {
      if (role[i] != Drop || !v->hasInitializer() || v->hasAvailableExternallyLinkage()) continue;
      if (v->hasAppendingLinkage()) {
        v->eraseFromParent();
        continue;
      }
      v->setInitializer(nullptr);
      v->setLinkage(GlobalValue::ExternalLinkage);
      v->setComdat(nullptr);
      v->clearMetadata();
    } else if (auto *a = dyn_cast<GlobalAlias>(gv[i])) {
      if (role[i] != Drop) continue;
      GlobalValue *d;
      if (auto *ft = dyn_cast<FunctionType>(a->getValueType()))
        d = Function::Create(ft, GlobalValue::ExternalLinkage, a->getAddressSpace(), "", &m);
      else
        d = new GlobalVariable(m, a->getValueType(), false, GlobalValue::ExternalLinkage, nullptr, "", nullptr,
                               a->getThreadLocalMode(), a->getAddressSpace());
      d->setVisibility(a->getVisibility());
      d->setDSOLocal(a->isDSOLocal());
      d->takeName(a);
      a->replaceAllUsesWith(d);
      a->eraseFromParent();
    }
  }
  return m.materializeAll();
}

// ---------------------------------------------------------------- back end

struct BackendOptions {
  std::string triple, cpu, features;
  TargetOptions target;
  std::optional<Reloc::Model> reloc;
  std::optional<CodeModel::Model> code;
  CodeGenOptLevel level = CodeGenOptLevel::Aggressive;
  unsigned opt = 3, size = 0;
  bool simplifyLibCalls = true;
};

BackendOptions backendOptions(clang::CompilerInstance &ci) {
  const clang::CodeGenOptions &cg = ci.getCodeGenOpts();
  const clang::LangOptions &lo = ci.getLangOpts();
  const clang::TargetOptions &to = ci.getTargetOpts();
  BackendOptions b;
  b.triple = to.Triple;
  b.cpu = to.CPU;
  b.features = join(to.Features.begin(), to.Features.end(), ",");
  b.opt = cg.OptimizationLevel;
  b.size = cg.OptimizeSize;
  b.simplifyLibCalls = cg.SimplifyLibCalls;
  b.reloc = cg.RelocationModel;
  if (cg.CodeModel == "large") b.code = CodeModel::Large;
  else if (cg.CodeModel == "medium") b.code = CodeModel::Medium;
  else if (cg.CodeModel == "kernel") b.code = CodeModel::Kernel;
  b.level = b.opt == 0 ? CodeGenOptLevel::None : b.opt == 1 ? CodeGenOptLevel::Less
          : b.opt == 2 ? CodeGenOptLevel::Default : CodeGenOptLevel::Aggressive;
  TargetOptions &t = b.target;
  t.UseInitArray = cg.UseInitArray;
  t.FunctionSections = cg.FunctionSections;
  t.DataSections = cg.DataSections;
  t.UniqueSectionNames = cg.UniqueSectionNames;
  t.EmulatedTLS = cg.EmulatedTLS;
  t.NoZerosInBSS = cg.NoZeroInitializedInBSS;
  t.EmitStackSizeSection = cg.StackSizeSection;
  t.EmitAddrsig = false;
#if LLVM_VERSION_MAJOR == 18  // later, only attributes and flags in the IR say this
  t.UnsafeFPMath = lo.AllowFPReassoc && lo.AllowRecip && lo.NoSignedZero && lo.ApproxFunc
                   && lo.getDefaultFPContractMode() == clang::LangOptions::FPM_Fast;
  t.ApproxFuncFPMath = lo.ApproxFunc;
  t.NoInfsFPMath = lo.NoHonorInfs;
  t.NoNaNsFPMath = lo.NoHonorNaNs;
  t.NoSignedZerosFPMath = lo.NoSignedZero;
#endif
  t.AllowFPOpFusion = lo.getDefaultFPContractMode() == clang::LangOptions::FPM_Fast ? FPOpFusion::Fast
                                                                                   : FPOpFusion::Standard;
  t.DebuggerTuning = cg.getDebuggerTuning();
  t.MCOptions.ABIName = to.ABI;
  t.MCOptions.AsmVerbose = false;
  return b;
}

const char *fastPipeline =
    "always-inline,function(sroa,early-cse,simplifycfg),cgscc(inline,function(sroa,early-cse,simplifycfg)),"
    "elim-avail-extern,globaldce,function(instcombine<no-verify-fixpoint>,simplifycfg)";
const char *balancedPipeline =
    "always-inline,function(sroa,early-cse,simplifycfg),"
    "cgscc(inline,function(sroa,early-cse<memssa>,simplifycfg)),elim-avail-extern,globaldce,"
    "function(instcombine<no-verify-fixpoint>,simplifycfg,loop-mssa(loop-rotate,licm),gvn,dse,adce,simplifycfg)";

bool compileModule(Module &m, const BackendOptions &b, SmallVectorImpl<char> &object, std::string &error) {
  auto t0 = Clock::now();
  const Target *target = TargetRegistry::lookupTarget(TripleArg(b.triple), error);
  if (!target) return false;
  std::unique_ptr<TargetMachine> tm(
      target->createTargetMachine(TripleArg(b.triple), b.cpu, b.features, b.target, b.reloc, b.code, b.level));
  m.setDataLayout(tm->createDataLayout());
  TargetLibraryInfoImpl tlii{Triple(b.triple)};
  if (!b.simplifyLibCalls) tlii.disableAllFunctions();

  {
    PipelineTuningOptions pto;
    pto.LoopVectorization = pto.SLPVectorization = b.opt > 1 && b.size < 2;
    PassBuilder pb(tm.get(), pto);
    LoopAnalysisManager lam;
    FunctionAnalysisManager fam;
    CGSCCAnalysisManager cgam;
    ModuleAnalysisManager mam;
    fam.registerPass([&] { return TargetLibraryAnalysis(tlii); });
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    ModulePassManager mpm;
    if (b.opt == 0) {
      mpm = pb.buildO0DefaultPipeline(OptimizationLevel::O0);
    } else if (opts.pipeline == Pipeline::Full) {
      OptimizationLevel l = b.size    ? sizeLevel(b.size)
                          : b.opt == 1  ? OptimizationLevel::O1 : b.opt == 2  ? OptimizationLevel::O2
                                                                              : OptimizationLevel::O3;
      mpm = pb.buildPerModuleDefaultPipeline(l);
    } else {
      // Coroutines and the like need passes that only the standard pipeline has.
      bool coroutines = m.getFunction("llvm.coro.begin") != nullptr;
      if (coroutines) mpm = pb.buildPerModuleDefaultPipeline(OptimizationLevel::O1);
      else if (Error e = pb.parsePassPipeline(mpm, opts.pipeline == Pipeline::Fast ? fastPipeline : balancedPipeline)) {
        error = toString(std::move(e));
        return false;
      }
    }
    mpm.run(m, mam);
  }
  auto t1 = Clock::now();
  if (opts.verify) {
    raw_string_ostream os(error);
    if (verifyModule(m, &os)) return false;
  }
  raw_svector_ostream out(object);
  legacy::PassManager pm;
  pm.add(new TargetLibraryInfoWrapperPass(tlii));
  if (tm->addPassesToEmitFile(pm, out, nullptr, CodeGenFileType::ObjectFile, /*DisableVerify=*/true)) {
    error = "the target cannot write object files";
    return false;
  }
  pm.run(m);
  stats.add(stats.opt, std::chrono::duration<double>(t1 - t0).count());
  stats.add(stats.codegen, since(t1));
  return true;
}

#include "ir-check.h"
#include "late-copies.h"
#include "stream.h"
#include "front-core.h"

std::optional<FrontCore> frontCore;  // set if --warp-front-core found one

// ---------------------------------------------------------------- one source file

// The pieces of a streamed file. The front end adds them while other threads fill earlier ones.
struct StreamState {
  struct Piece {
    SmallVector<char, 0> object;
    std::string error;
    Definitions defined;
  };
  std::deque<Piece> pieces;
  std::atomic<bool> cancel{false};
  LateCopies late;
  std::string suffix;
};

struct Unit {
  std::vector<const char *> args;  // cc1 arguments
  std::string output;              // the object file the driver planned
  std::string id;                  // names this file among those that may be linked together
  std::string diagnostics;
  bool largest = false;            // among the input files
  bool ok = false;
  BackendOptions backend;
  SmallVector<char, 0> bitcode;
  Plan plan;
  std::vector<SmallVector<char, 0>> objects;
  std::vector<std::string> errors;
  std::unique_ptr<StreamState> stream;
};

void runPartition(Unit &u, unsigned k) {
  auto t = Clock::now();
  LLVMContext ctx;
  ctx.setDiscardValueNames(true);
  MemoryBufferRef buf(StringRef(u.bitcode.data(), u.bitcode.size()), "unit");
  auto mod = getLazyBitcodeModule(buf, ctx, /*ShouldLazyLoadMetadata=*/true);
  if (!mod) {
    u.errors[k] = toString(mod.takeError());
    return;
  }
  Error e = u.plan.single ? (*mod)->materializeAll() : cutPartition(**mod, u.plan.role[k]);
  if (e) {
    u.errors[k] = toString(std::move(e));
    return;
  }
  stats.add(stats.read, since(t));
  if (!compileModule(**mod, u.backend, u.objects[k], u.errors[k]) && u.errors[k].empty())
    u.errors[k] = "code generation failed";
  double took = since(t);
  std::lock_guard<std::mutex> l(stats.m);
  if (took > stats.longest) stats.longest = took, stats.longestName = u.plan.largest[k];
}

void compileChunk(Unit &u, StreamState &st, StreamState::Piece &piece, Chunk &c, Clock::time_point begin) {
  if (opts.lateCopies) st.late.prepare(c.number);
  if (st.cancel) return;
  auto t = Clock::now();
  if (opts.lateCopies) {
    if (!st.late.import(*c.module, c.number, piece.error)) return;
    stats.add(stats.read, since(t));
    if (opts.checkIr) {  // the copies replaced declarations
      c.original.clear();
      for (const GlobalObject &g : c.module->global_objects())
        if (StringRef n = g.getName(); n.consume_back(st.suffix)) c.original[&g] = n.str();
    }
  }
  if (opts.checkIr) piece.defined = definitions(*c.module, c.original);
  c.original.clear();
  if (!compileModule(*c.module, u.backend, piece.object, piece.error) && piece.error.empty())
    piece.error = "code generation failed";
  double took = since(t);
  std::lock_guard<std::mutex> l(stats.m);
  if (took > stats.longest) stats.longest = took, stats.longestName = c.largest;
  if (std::getenv("WARP_TRACE")) {
    std::string line;
    raw_string_ostream(line) << format("TRACE %.4f %.4f %llu ", std::chrono::duration<double>(c.ready - begin).count(), took,
                                       (unsigned long long)c.weight) << c.largest;
    stats.trace.push_back(line);
  }
}

// Returns false when the file must be compiled in the usual way.
bool runStream(Unit &u, const std::string &self, Pool &pool) {
  auto t0 = Clock::now();
  auto refuse = [&](const std::string &why) {
    std::lock_guard<std::mutex> l(stats.m);
    stats.notes.insert(why);
    return false;
  };
  std::string text;
  raw_string_ostream os(text);
  clang::CompilerInstance ci;
  OptionDiagnostics diags(nullptr);
  if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), u.args, *diags, self.c_str())) return false;
  ci.createDiagnostics(printer(os, ci));
  ci.setVerboseOutputStream(os);
  const clang::LangOptions &lo = ci.getLangOpts();
  if (lo.CPlusPlus || lo.ObjC || lo.OpenMP || lo.CUDA || lo.OpenCL || lo.Blocks) return refuse("not plain C");
  if (ci.getCodeGenOpts().getDebugInfo() != llvm::codegenoptions::NoDebugInfo) return refuse("-g");
  if (ci.getCodeGenOpts().OptimizationLevel == 0) return refuse("-O0");
  if (!ci.createTarget()) return false;
  ci.getCodeGenOpts().DisableLLVMPasses = true;
  ci.getFrontendOpts().DisableFree = false;
  u.backend = backendOptions(ci);
  auto state = std::make_unique<StreamState>();
  StreamState &st = *state;
  u.stream = std::move(state);

  SHA1 h;
  h.update(ci.getFrontendOpts().Inputs[0].getFile());
  h.update(u.id);
  StreamAction action;
  action.suffix = ".warp." + toHex(ArrayRef<uint8_t>(h.final()).take_front(6), true);
  if (opts.lateCopies) action.late = &st.late;
  st.suffix = action.suffix;
  action.emit = [&](std::unique_ptr<Chunk> c) {
    st.pieces.emplace_back();
    StreamState::Piece &piece = st.pieces.back();
    uint64_t weight = c->weight;
    std::shared_ptr<Chunk> shared = std::move(c);
    pool.addPartition(weight, [&u, &st, &piece, shared, t0]() mutable {
      compileChunk(u, st, piece, *shared, t0);
      shared.reset();
    });
  };
  bool own = frontCore && u.largest;
  if (own) frontCore->take(pool.all());
  bool ok = ci.ExecuteAction(action);
  if (own) frontCore->release(pool.all());
  stats.add(stats.front, since(t0));
  if (!ok) {
    st.cancel = true;
    u.diagnostics = os.str();
    return true;  // u.ok stays false: a source error
  }
  if (!action.problem.empty()) {
    st.cancel = true;
    return refuse(action.problem);
  }
  u.diagnostics = os.str();
  u.ok = true;
  std::lock_guard<std::mutex> l(stats.m);
  stats.parts += unsigned(st.pieces.size());
  return true;
}

// Compares every definition with those of the same file compiled whole.
std::string checkStream(Unit &u, const std::string &self) {
  LLVMContext ctx;
  ctx.setDiscardValueNames(true);
  clang::CompilerInstance ci;
  OptionDiagnostics diags(nullptr);
  if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), u.args, *diags, self.c_str())) return "arguments";
  ci.createDiagnostics(new clang::IgnoringDiagConsumer);
  ci.getCodeGenOpts().DisableLLVMPasses = true;
  clang::EmitLLVMOnlyAction whole(&ctx);
  ci.ExecuteAction(whole);
  std::unique_ptr<Module> m = whole.takeModule();
  if (!m) return "cannot compile the whole file";
  Definitions want = definitions(*m, NameMap());
  std::map<std::string, unsigned> times;
  std::string bad;
  unsigned wrong = 0, copies = 0;
  auto report = [&](const std::string &what) {
    if (++wrong <= 6) bad += "\n  " + what;
  };
  for (auto &piece : u.stream->pieces)
    for (auto &[name, d] : piece.defined) {
      StringRef source = name;
      bool copy = source.consume_back(" (import)");
      auto it = want.find(source.str());
      if (it == want.end()) it = want.find(name);
      if (it != want.end() && it->second.hash != d.hash) report(name + " differs");
      if (copy) {
        ++copies;
        continue;
      }
      ++times[name];
      if (it == want.end() ? d.strong : it->second.strong != d.strong) report(name + " has other linkage");
    }
  for (auto &[name, d] : want) {
    if (StringRef(name).ends_with(" (import)") || times[name] == 1) continue;
    const Function *f = m->getFunction(name);
    if (f && f->hasLocalLinkage() && f->hasFnAttribute(Attribute::AlwaysInline)) continue;  // one copy in each user
    report(name + (times[name] ? " is defined twice" : " is missing"));
  }
  errs() << "clang-warp: IR check: " << want.size() << " definitions, " << copies << " inlining copies, " << wrong
         << " wrong\n";
  return wrong ? "IR check failed:" + bad : "";
}

void addPartitions(Unit &u, Pool &pool);
bool afterFront(Unit &u, std::unique_ptr<Module> m, double front);

void runUnit(Unit &u, const std::string &self, Pool &pool) {
  if (opts.stream && runStream(u, self, pool)) return;
  auto t0 = Clock::now();
  raw_string_ostream os(u.diagnostics);
  auto ctx = std::make_unique<LLVMContext>();
  ctx->setDiscardValueNames(true);
  clang::CompilerInstance ci;
  OptionDiagnostics diags(&os);
  if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), u.args, *diags, self.c_str())) return;
  ci.createDiagnostics(printer(os, ci));
  ci.setVerboseOutputStream(os);
  ci.getCodeGenOpts().DisableLLVMPasses = true;
  ci.getFrontendOpts().DisableFree = false;
  clang::EmitLLVMOnlyAction action(ctx.get());
  bool ok = ci.ExecuteAction(action);
  std::unique_ptr<Module> m = action.takeModule();
  if (!ok || !m) return;
  u.backend = backendOptions(ci);
  if (!afterFront(u, std::move(m), since(t0))) return;
  addPartitions(u, pool);
}

void addPartitions(Unit &u, Pool &pool) {
  for (unsigned k = 0; k < u.plan.nparts; ++k) pool.addPartition(u.plan.weight[k], [&u, k] { runPartition(u, k); });
}

// Cuts the module of a file into partitions, or compiles it here if it is small. True if there are partitions to compile.
bool afterFront(Unit &u, std::unique_ptr<Module> m, double front) {
  if (opts.whole) {
    auto t = Clock::now();
    BitcodeWriter w(u.bitcode);
    w.writeModule(*m, /*ShouldPreserveUseListOrder=*/false);
    w.writeSymtab();
    w.writeStrtab();
    std::lock_guard<std::mutex> l(stats.m);
    stats.front += front, stats.write += since(t);
    u.ok = true;
    return false;
  }

  auto t1 = Clock::now();
  SHA1 h;
  h.update(m->getSourceFileName());
  h.update(u.id);  // stable: never the random name of a temporary file
  std::string uniq = toHex(ArrayRef<uint8_t>(h.final()).take_front(6), true);
  u.plan = Planner(*m).run(uniq);
  double plan = since(t1);
  unsigned n = u.plan.nparts;
  u.objects.resize(n);
  u.errors.resize(n);
  {
    std::lock_guard<std::mutex> l(stats.m);
    stats.front += front, stats.plan += plan, stats.parts += n;
  }
  u.ok = true;
  if (u.plan.single) {  // no split: keep going in this context
    if (!compileModule(*m, u.backend, u.objects[0], u.errors[0]) && u.errors[0].empty())
      u.errors[0] = "code generation failed";
    return false;
  }
  auto t2 = Clock::now();
  {
    BitcodeWriter w(u.bitcode);
    w.writeModule(*m, /*ShouldPreserveUseListOrder=*/false);
    w.writeSymtab();
    w.writeStrtab();
  }
  stats.add(stats.write, since(t2));
  return true;
}

#include "whole.h"
#include "layers.h"
#include "advise.h"

// ---------------------------------------------------------------- linking

int memoryFile(ArrayRef<char> data) {
  int fd = memfd_create("clang-warp", 0);
  for (size_t at = 0; fd >= 0 && at < data.size();) {
    ssize_t w = write(fd, data.data() + at, data.size() - at);
    if (w <= 0) return close(fd), -1;
    at += size_t(w);
  }
  return fd;
}
std::string fdPath(int fd) { return "/proc/self/fd/" + std::to_string(fd); }

bool linkInProcess(ArrayRef<const char *> args, raw_ostream &messages = errs()) {
  lld::Result r = lld::lldMain(args, outs(), messages, {{lld::Gnu, &lld::elf::link}});
  return r.retCode == 0;
}

[[noreturn]] void runStockClang(const std::string &clang, ArrayRef<const char *> args, StringRef why) {
  if (opts.advise) {
    outs() << "clang-warp: use clang itself. clang-warp would only pass this command on: " << why << ".\n";
    outs().flush();
    _exit(opts.adviseRow ? 3 : 0);
  }
  if (opts.time) errs() << "clang-warp: using stock clang: " << why << "\n";
  errs().flush();
  std::vector<char *> argv{const_cast<char *>(clang.c_str())};
  for (const char *a : args) argv.push_back(const_cast<char *>(a));
  argv.push_back(nullptr);
  execv(clang.c_str(), argv.data());
  errs() << "clang-warp: cannot run " << clang << "\n";
  _exit(127);
}

const char *usage =
    "clang-warp [clang options] <files>\n"
    "  -j <n>                              threads (default: all cores)\n"
    "  --warp-pipeline=fast|balanced|full  optimizer passes (default: balanced; full = clang's own)\n"
    "  --warp-time                         phase times on standard error\n"
    "  --warp-partition=<n>                IR instructions per partition (default: 14000)\n"
    "  --warp-import=<n>                   largest function imported for inlining (default: 60)\n"
    "  --warp-stream                       compile one C file while it is parsed (experimental)\n"
    "  --warp-check-ir                     the same, and compare all IR with that of the whole file\n"
    "  --warp-front-core                   with --warp-stream: a fast core of its own for the front end (experiment)\n"
    "  --warp-late-copies                  with --warp-stream: other threads make the inlining copies (experiment)\n"
    "  --warp-whole                        optimize all files of the command as one program; -flto does it for C\n"
    "  --warp-advise                       look at the files and say which options suit them; compiles nothing\n"
    "  --warp-layers                       C++ files that start alike share the reading of it (experiment)\n"
    "  --warp-verify                       run the IR verifier on every partition\n"
    "Every other option is clang's. Run it as clang-warp++ to link the C++ library.\n";

}  // namespace

// Many threads that grow their heaps 4 KiB at a time contend for the process's memory map. glibc can ask for huge
// pages instead, but only through its environment variable, read at start-up: so set it and start again. Small
// inputs skip this, since the second start costs about 10 ms.
static void useHugePages(int argc, char **argv) {
  if (std::getenv("GLIBC_TUNABLES")) return;
  uint64_t bytes = 0;
  for (int i = 1; i < argc; ++i) {
    uint64_t size = 0;
    if (argv[i][0] != '-' && !sys::fs::is_directory(argv[i]) && !sys::fs::file_size(argv[i], size)) bytes += size;
  }
  if (bytes < 256 * 1024) return;
  setenv("GLIBC_TUNABLES", "glibc.malloc.hugetlb=1", 1);
  execv("/proc/self/exe", argv);  // on failure, go on without
}

int main(int argc, char **argv) {
  useHugePages(argc, argv);
  auto start = Clock::now();
  InitLLVM init(argc, argv);
  InitializeNativeTarget();
  InitializeNativeTargetAsmPrinter();
  InitializeNativeTargetAsmParser();

  std::vector<const char *> user;
  bool isCxx = StringRef(argv[0]).ends_with("++");
  auto number = [](StringRef s, auto &out) {
    if (s.getAsInteger(10, out) || out == 0) {
      errs() << "clang-warp: bad number '" << s << "'\n";
      exit(2);
    }
  };
  for (int i = 1; i < argc; ++i) {
    StringRef a = argv[i];
    if (a == "--warp-help") return outs() << usage, 0;
    if (a == "-j" && i + 1 < argc) number(argv[++i], opts.jobs);
    else if (a.starts_with("-j")) number(a.drop_front(2), opts.jobs);
    else if (a == "--warp-time") opts.time = true;
    else if (a == "--warp-verify") opts.verify = true;
    else if (a == "--warp-front-core") opts.frontCore = true;
    else if (a == "--warp-late-copies") opts.lateCopies = true;
    else if (a == "--warp-whole") opts.whole = true;
    else if (a == "--warp-layers") opts.layers = true;
    else if (a == "--warp-advise") opts.advise = true;
    else if (a == "--warp-advise=row") opts.advise = opts.adviseRow = true;
    else if (a == "--warp-stream") opts.stream = true;
    else if (a == "--warp-check-ir") opts.stream = opts.checkIr = true;
    else if (a.consume_front("--warp-partition=")) number(a, opts.partWeight), opts.chunkWeight = opts.partWeight;
    else if (a.consume_front("--warp-import=")) number(a, opts.importLimit), opts.importSet = true;
    else if (a.consume_front("--warp-pipeline=")) {
      opts.pipelineSet = true;
      if (a == "fast") opts.pipeline = Pipeline::Fast;
      else if (a == "balanced") opts.pipeline = Pipeline::Balanced;
      else if (a == "full") opts.pipeline = Pipeline::Full;
      else return errs() << "clang-warp: unknown pipeline '" << a << "'\n", 2;
    } else user.push_back(argv[i]);
  }
  if (!opts.jobs) opts.jobs = std::max(1u, std::thread::hardware_concurrency());

  const char *dir = std::getenv("CLANG_WARP_LLVM");
  std::string clang = std::string(dir ? dir : CLANG_WARP_LLVM_DIR) + "/bin/" + (isCxx ? "clang++" : "clang");

  // The stock driver plans the work: cc1 jobs and the link line.
  std::vector<const char *> args{clang.c_str()};
  if (isCxx) args.push_back("--driver-mode=g++");
  // -flto asks for what --warp-whole does. The other cases of -flto go to the stock clang, with the same arguments.
  bool asked = opts.whole, lto = false;
  for (StringRef a : user) {
    if (a == "-flto" || a.starts_with("-flto=")) lto = true;
    if (a == "-fno-lto") lto = false;
  }
  if (lto) opts.whole = !opts.advise;
  if (lto && !opts.pipelineSet) opts.pipeline = Pipeline::Full;  // it is asked for the program's speed
  for (const char *a : user)
    if (!lto || !StringRef(a).starts_with("-flto")) args.push_back(a);
  args.push_back("-fuse-ld=lld");
  args.push_back("-Qunused-arguments");
  OptionDiagnostics options(&errs(), errs().has_colors());
  clang::DiagnosticsEngine &diags = *options;
  clang::driver::Driver driver(clang, sys::getDefaultTargetTriple(), diags);
  driver.setCheckInputsExist(true);
  std::unique_ptr<clang::driver::Compilation> comp(driver.BuildCompilation(args));
  if (!comp || diags.hasErrorOccurred()) return 1;

  std::deque<Unit> units;
  const clang::driver::Command *link = nullptr;
  for (const clang::driver::Command &job : comp->getJobs()) {
    StringRef tool = job.getCreator().getName();
    if (tool == "clang" && !link) {
      const auto &a = job.getArguments();
      if (a.empty() || StringRef(a[0]) != "-cc1") runStockClang(clang, user, "unknown compile step");
      Unit u;
      bool object = false, plain = true;
      for (size_t i = 1; i < a.size(); ++i) {
        StringRef s = a[i];
        object |= s == "-emit-obj";
        plain &= !s.starts_with("-fsanitize") && !s.starts_with("-fprofile") && !s.starts_with("-flto")
              && !s.starts_with("-split-dwarf") && !s.starts_with("-fembed-") && !s.starts_with("-fxray");
        if (s == "-o" && i + 1 < a.size()) u.output = a[i + 1];
        u.args.push_back(a[i]);
      }
      if (!object || !plain || u.output.empty() || u.output == "-")
        runStockClang(clang, user, "an option or output this driver does not handle");
      units.push_back(std::move(u));
    } else if (job.getCreator().isLinkJob() && !link) {
      link = &job;
    } else {
      runStockClang(clang, user, "a step this driver does not handle");
    }
  }
  if (units.empty()) runStockClang(clang, user, "nothing to compile");
  if (link && !StringRef(link->getExecutable()).contains("lld")) runStockClang(clang, user, "another linker");

  for (size_t i = 0; i < units.size(); ++i) units[i].id = link ? std::to_string(i) : units[i].output;

  if (opts.advise) {
    std::string noWhole = link ? notWhole(user, units, false) : "the command does not link";
    int code = advise(units, clang, noWhole);
    outs().flush();
    comp->CleanupFileList(comp->getTempFiles());
    return code;
  }

  // For the stock clang: with -flto the linker must read this LLVM's bitcode.
  std::vector<const char *> linking = user;
  if (lto && none_of(user, [](StringRef a) { return a.starts_with("-fuse-ld="); })) linking.push_back("-fuse-ld=lld");
  if (opts.whole && !link) {  // -c: there is no program yet
    if (lto) runStockClang(clang, user, "-flto without a link step");
    opts.whole = false;
  }
  if (opts.whole)
    if (std::string why = notWhole(user, units, asked); !why.empty()) runStockClang(clang, linking, "whole program: " + why);
  if (opts.whole) opts.stream = false;
  // Inlining across files is the point: with 60, Lua gains almost nothing.
  if (opts.whole && !opts.importSet) opts.importLimit = 300;

  // -mllvm options are process-wide in LLVM: accept them only when every file has the same ones.
  std::vector<std::string> llvmArgs{"clang-warp"};
  for (size_t i = 0; i < units[0].args.size(); ++i)
    if (StringRef(units[0].args[i]) == "-mllvm" && i + 1 < units[0].args.size()) llvmArgs.push_back(units[0].args[i + 1]);
  if (llvmArgs.size() > 1) {
    std::vector<const char *> v;
    for (auto &s : llvmArgs) v.push_back(s.c_str());
    cl::ParseCommandLineOptions(int(v.size()), v.data());
  }

  if (opts.frontCore && opts.stream && opts.jobs > 1) {
    frontCore.emplace();
    std::string text;
    if (!frontCore->find()) frontCore.reset(), text = "none to choose";
    else text = frontCore->text();
    if (opts.time) errs() << "clang-warp: core for the front end: " << text << "\n";
    uint64_t most = 0;
    Unit *big = nullptr;
    for (Unit &u : units) {
      uint64_t size = 0;
      if (!u.args.empty() && !sys::fs::file_size(u.args.back(), size) && size > most) most = size, big = &u;
    }
    if (big) big->largest = true;
  }

  Layers layers(units);
  if (opts.layers && !opts.stream) layers.start(clang, opts.jobs);
  {
    Pool pool(opts.jobs);
    auto front = [&](unsigned i) { pool.addFrontEnd([&u = units[i], &clang, &pool] { runUnit(u, clang, pool); }); };
    std::thread collector;
    if (layers.count) {
      pool.around = [](const std::function<void()> &job) {
        Slot s;
        job();
      };
      pool.hold();
      collector = std::thread([&] {
        layers.collect([&](unsigned i, bool ok) {
          if (!ok) return front(i);
          units[i].ok = true;
          if (!opts.whole && !units[i].plan.single) addPartitions(units[i], pool);
        });
        pool.release();
      });
    }
    for (unsigned i = 0; i < units.size(); ++i)
      if (!layers.has(i)) front(i);
    OutsideNames outside;
    std::string notRead;
    if (opts.whole)
      pool.addFrontEnd([&] {
        notRead = outside.read(link->getArguments(), [&](StringRef a) {
          return any_of(units, [&](const Unit &u) { return u.output == a; });
        });
      });
    pool.wait();
    if (collector.joinable()) collector.join();
    bool ok = true;
    for (Unit &u : units) ok &= u.ok;
    if (opts.whole && ok) {
      std::string why = notRead.empty() ? runWhole(units, outside, pool) : notRead;
      if (!why.empty()) comp->CleanupFileList(comp->getTempFiles()), runStockClang(clang, linking, "whole program: " + why);
    }
  }
  double compiled = since(start);

  bool failed = false;
  for (Unit &u : units) {
    if (u.stream && !u.stream->cancel) {
      if (u.ok && opts.checkIr)
        if (std::string e = checkStream(u, clang); !e.empty()) u.errors.push_back(e);
      for (auto &piece : u.stream->pieces) {
        u.objects.push_back(std::move(piece.object));
        if (!piece.error.empty()) u.errors.push_back(piece.error);
      }
    }
    if (!opts.whole || !u.ok) errs() << u.diagnostics;  // otherwise after the link, which may start all over
    failed |= !u.ok;
    for (const std::string &e : u.errors)
      if (!e.empty()) errs() << "clang-warp: error: " << e << "\n", failed = true;
  }
  auto cleanup = [&] { comp->CleanupFileList(comp->getTempFiles()); };
  if (failed) return cleanup(), 1;

  auto t = Clock::now();
  bool ok = true;
  std::vector<std::vector<std::string>> paths(units.size());
  for (size_t i = 0; i < units.size(); ++i) {
    Unit &u = units[i];
    if (!link && u.objects.size() == 1) {
      std::error_code ec;
      raw_fd_ostream f(u.output, ec);
      if (ec) return errs() << "clang-warp: " << u.output << ": " << ec.message() << "\n", cleanup(), 1;
      f.write(u.objects[0].data(), u.objects[0].size());
      continue;
    }
    for (auto &o : u.objects) {
      int fd = memoryFile(o);
      if (fd < 0) return errs() << "clang-warp: out of memory for objects\n", cleanup(), 1;
      paths[i].push_back(fdPath(fd));
      o = SmallVector<char, 0>();
    }
    if (!link) {  // -c: one relocatable object from the partitions
      std::vector<const char *> v{"ld.lld", "-r", "-o", u.output.c_str()};
      for (auto &p : paths[i]) v.push_back(p.c_str());
      ok &= linkInProcess(v);
    }
  }
  if (link) {
    std::vector<const char *> v{"ld.lld"};
    std::string threads = "--threads=" + std::to_string(std::min(opts.jobs, 16u));
    v.push_back(threads.c_str());
    for (const char *a : link->getArguments()) {
      bool ours = false;
      for (size_t i = 0; i < units.size() && !ours; ++i)
        if (units[i].output == a) {
          ours = true;
          for (auto &p : paths[i]) v.push_back(p.c_str());
        }
      if (!ours) v.push_back(a);
    }
    std::string messages;
    raw_string_ostream os(messages);
    ok = linkInProcess(v, opts.whole ? static_cast<raw_ostream &>(os) : errs());
    if (opts.whole) {
      if (!ok) cleanup(), runStockClang(clang, linking, "whole program: the link failed");
      for (Unit &u : units) errs() << u.diagnostics;
      errs() << os.str();
    }
  }
  cleanup();
  if (opts.time || opts.checkIr)
    for (auto &n : stats.notes) errs() << "clang-warp: not streamed: " << n << "\n";
  std::sort(stats.trace.begin(), stats.trace.end());
  for (auto &line : stats.trace) errs() << line << "\n";
  if (opts.time) {
    errs() << format("clang-warp: %u files, %llu IR instructions, %u partitions, %u locals shared, "
                     "%llu instructions imported (%.0f%%), %u threads\n",
                     unsigned(units.size()), (unsigned long long)stats.insts, stats.parts, stats.promoted,
                     (unsigned long long)stats.imported, 100.0 * stats.imported / std::max<uint64_t>(stats.insts, 1),
                     opts.jobs)
           << (layers.count ? "  layers: " + std::to_string(layers.count) + " files read in " + std::to_string(layers.trees)
                                  + " trees, " + std::to_string(layers.again) + " again in the usual way\n" : std::string())
           << format("  front end %7.3f s   (thread time, all files)\n", stats.front)
           << format("  plan      %7.3f s\n  serialize %7.3f s\n", stats.plan, stats.write)
           << format("  merge     %7.3f s   (one thread)\n", stats.merge)
           << format("  read      %7.3f s\n  optimize  %7.3f s\n  codegen   %7.3f s\n", stats.read, stats.opt,
                     stats.codegen)
           << format("  longest partition %.3f s, with %s\n", stats.longest, stats.longestName.c_str())
           << format("  link      %7.3f s   (wall)\n  total     %7.3f s   (wall; compiled by %.3f s)\n", since(t),
                     since(start), compiled);
  }
  errs().flush();
  outs().flush();
#ifdef CLANG_WARP_PROFILE  // instrumented build: _exit skips the profile's own exit handler
  __llvm_profile_write_file();
#endif
  _exit(ok ? 0 : 1);
}
