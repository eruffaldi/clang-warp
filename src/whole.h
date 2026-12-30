// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// All files of a command as one program (-flto, --warp-whole). Included once, by clang-warp.cpp.
//
// The modules of all files are joined in memory and cut into partitions like a single file. Names that nothing outside
// can see become local, and what nobody uses disappears. What is outside: the libraries and objects on the link line,
// whose symbol tables are read; assembly; custom sections, which the linker may collect.

#pragma once

// Every symbol that the libraries and other objects of a link line define or need.
class OutsideNames {
  StringSet<> names;
  std::string problem;
  std::vector<std::string> dirs;
  std::set<std::string> done;

  void symbols(object::ObjectFile &o) {
    auto add = [&](const object::SymbolRef &s) {
      auto flags = s.getFlags();
      if (!flags) return consumeError(flags.takeError());
      if (!(*flags & (object::SymbolRef::SF_Global | object::SymbolRef::SF_Undefined | object::SymbolRef::SF_Weak))) return;
      auto n = s.getName();
      if (!n) return consumeError(n.takeError());
      if (!n->empty()) names.insert(n->split('@').first);
    };
    if (auto *e = dyn_cast<object::ELFObjectFileBase>(&o); e && e->getEType() == ELF::ET_DYN)
      for (const object::ELFSymbolRef &s : e->getDynamicSymbolIterators()) add(s);
    else
      for (const object::SymbolRef &s : o.symbols()) add(s);
  }
  void file(const std::string &path) {
    if (!problem.empty() || !done.insert(path).second) return;
    auto buffer = MemoryBuffer::getFile(path, false, false);
    if (!buffer) return void(problem = "cannot read " + path);
    StringRef text = (*buffer)->getBuffer();
    if (text.starts_with("!<thin>")) return void(problem = "a thin archive");
    if (text.starts_with("/*") || text.starts_with("GROUP") || text.starts_with("INPUT") || text.starts_with("OUTPUT_FORMAT")) {
      // A linker script in the place of a library, as libc.so and libm.so are.
      std::string plain;
      for (size_t i = 0; i < text.size(); ++i) {
        if (text.substr(i).starts_with("/*")) {
          size_t e = text.find("*/", i + 2);
          if (e == StringRef::npos) break;
          i = e + 1;
        } else plain += is_contained({'(', ')', ',', '\n', '\t'}, text[i]) ? ' ' : text[i];
      }
      SmallVector<StringRef, 16> words;
      SplitString(plain, words);
      for (size_t i = 0; i < words.size(); ++i) {
        StringRef w = words[i];
        if (w == "OUTPUT_FORMAT") ++i;
        else if (w == "GROUP" || w == "INPUT" || w == "AS_NEEDED") continue;
        else if (w.starts_with("-l")) library(w.drop_front(2), false);
        else if (w.starts_with("/")) file(w.str());
        else if (std::string near = sys::path::parent_path(path).str() + "/" + w.str(); sys::fs::exists(near)) file(near);
        else if (w.ends_with(".a") || w.contains(".so")) library((":" + w).str(), false);
        else return void(problem = "a linker script in " + path);
      }
      return;
    }
    auto bin = object::createBinary((*buffer)->getMemBufferRef());
    if (!bin) return void(problem = toString(bin.takeError()));
    if (auto *o = dyn_cast<object::ObjectFile>(bin->get())) return symbols(*o);
    auto *a = dyn_cast<object::Archive>(bin->get());
    if (!a) return void(problem = "an unknown kind of file: " + path);
    Error e = Error::success();
    for (const object::Archive::Child &c : a->children(e)) {
      auto member = c.getAsBinary();
      if (!member) {
        problem = toString(member.takeError());
        break;
      }
      if (auto *o = dyn_cast<object::ObjectFile>(member->get())) symbols(*o);
      else problem = "an unknown member in " + path;
    }
    if (e) problem = toString(std::move(e));
  }
  void library(StringRef name, bool onlyStatic) {
    for (const std::string &d : dirs)
      for (StringRef end : {".so", ".a"}) {
        if (onlyStatic && end == ".so") continue;
        std::string path = d + "/" + (name.starts_with(":") ? name.drop_front().str() : ("lib" + name + end).str());
        if (sys::fs::exists(path)) return file(path);
      }
    problem = "library " + name.str() + " not found";
  }

public:
  bool exports = false;  // the program shows its symbols to libraries loaded later

  // Returns why it cannot be known, or nothing.
  std::string read(ArrayRef<const char *> link, function_ref<bool(StringRef)> ours) {
    bool onlyStatic = false;
    for (StringRef a : link)
      if (a.starts_with("-L")) dirs.push_back(a.drop_front(2).str());
    for (size_t i = 0; i < link.size(); ++i) {
      StringRef a = link[i];
      if (a == "-o" || a == "-z" || a == "-m" || a == "-dynamic-linker" || a == "-rpath" || a == "-soname") ++i;
      else if (a == "-static" || a == "-Bstatic") onlyStatic = true;
      else if (a == "-Bdynamic") onlyStatic = false;
      else if (a == "-export-dynamic" || a == "--export-dynamic" || a == "-E") exports = true;
      else if (a.starts_with("-l")) library(a.drop_front(2), onlyStatic);
      else if (!a.starts_with("-") && !ours(a)) file(a.str());
    }
    return problem;
  }
  bool contains(StringRef n) const { return names.contains(n); }
};

// Why this command must go to the stock clang, or nothing. "asked": by --warp-whole, not -flto.
std::string notWhole(ArrayRef<const char *> user, const std::deque<Unit> &units, bool asked) {
  for (StringRef a : user) {
    StringRef l = a;
    if (l.consume_front("-Wl,")) {
      SmallVector<StringRef, 4> parts;
      l.split(parts, ',');
      for (size_t i = 0; i < parts.size(); ++i) {
        StringRef p = parts[i];
        if (p == "-rpath") ++i;
        else if (!p.starts_with("-rpath=") && !is_contained({"--gc-sections", "-gc-sections", "-s", "-S", "--strip-all", "--strip-debug", "-O0", "-O1", "-O2",
                           "--as-needed", "--no-as-needed", "--start-group", "--end-group", "-(", "-)", "-z", "now", "relro",
                           "noexecstack", "-export-dynamic", "--export-dynamic", "-E"}, p))
          return "the linker option " + p.str();
      }
    }
    if (a == "-Xlinker" || a.starts_with("-T") || a == "-shared" || a == "-r" || a.starts_with("-nostd")
        || a == "-nostartfiles" || a == "-nodefaultlibs" || a == "-nolibc" || a.starts_with("-fuse-ld="))
      return "the option " + a.str();
  }
  if (asked) return "";
  for (const Unit &u : units)
    for (size_t i = 0; i < u.args.size(); ++i) {
      StringRef a = u.args[i];
      if (a == "-x" && i + 1 < u.args.size() && StringRef(u.args[i + 1]) != "c") return "not C";
      if (a == "-O0") return "-O0";
      if (a.starts_with("-debug-info-kind")) return "-g";
    }
  return "";
}

// Joins the modules of all files in units[0], then cuts the result. Returns why it was not possible, or nothing.
std::string runWhole(std::deque<Unit> &units, const OutsideNames &outside, Pool &pool) {
  auto t = Clock::now();
  Unit &u = units[0];
  for (Unit &x : units) {
    const BackendOptions &a = u.backend, &b = x.backend;
    if (a.triple != b.triple || a.cpu != b.cpu || a.features != b.features || a.opt != b.opt || a.size != b.size
        || a.reloc != b.reloc || a.code != b.code || a.simplifyLibCalls != b.simplifyLibCalls)
      return "the files have different options";
  }
  LLVMContext ctx;
  ctx.setDiscardValueNames(true);
  ctx.setDiagnosticHandlerCallBack(ignoreDiagnostic);  // on an error the stock clang starts over and reports it
  auto all = std::make_unique<Module>("whole", ctx);
  Linker linker(*all);
  for (size_t i = 0; i < units.size(); ++i) {
    auto m = parseBitcodeFile(MemoryBufferRef(StringRef(units[i].bitcode.data(), units[i].bitcode.size()), "file"), ctx);
    if (!m) return toString(m.takeError());
    if (!i) {
      all->setDataLayout((*m)->getDataLayout());
      all->setTargetTriple((*m)->getTargetTriple());
    }
    if (linker.linkInModule(std::move(*m))) return "the files cannot be joined";
    units[i].bitcode = SmallVector<char, 0>();
  }
  if (!outside.exports) {
    // Assembly mentions symbols as text.
    std::string assembly = moduleAsm(*all);
    SmallPtrSet<const InlineAsm *, 16> seen;
    for (const Function &f : *all)
      for (const Instruction &in : instructions(f))
        if (auto *cb = dyn_cast<CallBase>(&in))
          if (auto *a = dyn_cast<InlineAsm>(cb->getCalledOperand()); a && seen.insert(a).second)
            assembly += "\n" + StringRef(a->getAsmString()).str();
    StringSet<> inAssembly;
    for (size_t i = 0; i < assembly.size();) {
      auto word = [&](char c) { return isAlnum(c) || c == '_' || c == '.' || c == '$'; };
      size_t e = i;
      while (e < assembly.size() && word(assembly[e])) ++e;
      if (e > i) inAssembly.insert(StringRef(assembly).slice(i, e));
      i = std::max(e, i + 1);
    }
    internalizeModule(*all, [&](const GlobalValue &g) {
      StringRef n = g.getName();
      n.consume_front("\1");
      return n == "main" || g.hasSection() || outside.contains(n) || inAssembly.contains(n);
    });
  }
  {
    PassBuilder pb;
    LoopAnalysisManager lam;
    FunctionAnalysisManager fam;
    CGSCCAnalysisManager cgam;
    ModuleAnalysisManager mam;
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    GlobalDCEPass().run(*all, mam);
  }
  u.plan = Planner(*all).run("whole");
  unsigned n = u.plan.nparts;
  if (u.plan.weight.empty()) u.plan.weight.assign(n, 1), u.plan.largest.assign(n, "");  // too small to cut
  u.objects.resize(n);
  u.errors.resize(n);
  stats.parts += n;
  {
    BitcodeWriter w(u.bitcode);
    w.writeModule(*all, /*ShouldPreserveUseListOrder=*/false);
    w.writeSymtab();
    w.writeStrtab();
  }
  stats.merge = since(t);
  for (unsigned k = 0; k < n; ++k) pool.addPartition(u.plan.weight[k], [&u, k] { runPartition(u, k); });
  pool.wait();
  return "";
}
