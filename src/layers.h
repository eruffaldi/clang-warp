// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Header layers for C++ (--warp-layers). Included once, by clang-warp.cpp. The design is in design/header-layers.md.
//
// Files with equal options that start with the same lines are read together, by one process. Where they part, it forks:
// each child has the whole state of clang in memory, puts its own next lines into the main file, and goes on. Each file
// goes through exactly its own text, so nothing about its meaning changes.
//
// The processes start before any thread. They hand their results over in shared memory; the rest of the build is in the
// main process as usual. Whatever does not work out is compiled again in the usual way.

#pragma once

// The processors that front-end processes and threads may use together. A process that dies with one of them leaves its
// number behind, so that the main process can take it back.
struct Slots {
  sem_t free;
  pid_t owner;                 // the main process
  std::atomic<pid_t> held[1];  // by processes other than the main one; as many as there are processors

  void take() {
    for (;;) {
      timespec t;
      clock_gettime(CLOCK_REALTIME, &t);
      ++t.tv_sec;
      if (!sem_timedwait(&free, &t)) break;
      if (errno == ETIMEDOUT && getpid() != owner && kill(owner, 0)) _exit(1);  // nobody waits for the result
    }
  }
  void takeAs(unsigned jobs) {
    take();
    for (unsigned k = 0; k < jobs; ++k) {
      pid_t none = 0;
      if (held[k].compare_exchange_strong(none, getpid())) return;
    }
  }
  void giveAs(unsigned jobs) {
    pid_t me = getpid();
    for (unsigned k = 0; k < jobs; ++k) {
      pid_t mine = me;
      if (held[k].compare_exchange_strong(mine, 0)) return void(sem_post(&free));
    }
  }
  // Called by the main process now and then.
  void recover(unsigned jobs) {
    for (unsigned k = 0; k < jobs; ++k) {
      pid_t p = held[k];
      if (!p) continue;
      auto stat = MemoryBuffer::getFileAsStream("/proc/" + std::to_string(p) + "/stat");
      if (stat && !(*stat)->getBuffer().rsplit(')').second.starts_with(" Z")) continue;
      if (held[k].compare_exchange_strong(p, 0)) sem_post(&free);
    }
  }
};
static Slots *slots = nullptr;
struct Slot {
  Slot() {
    if (slots) slots->take();
  }
  ~Slot() {
    if (slots) sem_post(&slots->free);
  }
};

bool afterFront(Unit &u, std::unique_ptr<Module> m, double front);

// A main file, cut into lines of directives that end with an #include, and the rest.
struct LayeredFile {
  std::vector<std::string> layers;
  std::vector<unsigned> lines;  // where each line of the layers is in the file
  std::string tail;

  void read(StringRef path, StringRef text) {
    size_t at = 0, end = 0;
    unsigned line = 1, tailLine = 1;
    std::string layer;
    std::vector<unsigned> where;
    if (text.starts_with("\xef\xbb\xbf")) at = text.size();
    while (at < text.size()) {
      size_t e = std::min(text.find('\n', at), text.size());
      StringRef l = text.slice(at, e).trim();
      size_t next = e + 1;
      unsigned count = 1;
      if (l.ends_with("\\") || l.contains("?" "?/")) break;  // goes on in the next line
      if (l.starts_with("/*")) {
        size_t c = text.find("*/", text.find("/*", at) + 2);
        if (c == StringRef::npos) break;
        size_t nl = text.find('\n', c);
        if (nl == StringRef::npos || !text.slice(c + 2, nl).trim().empty()) break;
        count = unsigned(text.slice(at, nl + 1).count('\n'));
        next = nl + 1;
      } else if (l.starts_with("#")) {
        StringRef d = l.drop_front().ltrim();
        bool include = d.starts_with("include");
        if (!include && !d.starts_with("define") && !d.starts_with("undef") && !d.starts_with("pragma")) break;
        if (d.contains("__LINE__")) break;
        if (include) {  // a comment after it does not count
          StringRef name = d.drop_front(7).ltrim();
          size_t close = name.starts_with("<") ? name.find('>') : name.starts_with("\"") ? name.find('"', 1) : StringRef::npos;
          if (close == StringRef::npos) break;
          StringRef rest = name.drop_front(close + 1).trim();
          if (!rest.empty() && !rest.starts_with("//")
              && !(rest.starts_with("/*") && rest.ends_with("*/") && rest.find("*/") == rest.size() - 2)) break;
          layer += "#include " + name.take_front(close + 1).str() + "\n";
        } else {
          if (size_t c = l.rfind("/*"); c != StringRef::npos && l.find("*/", c) == StringRef::npos) break;
          layer += l.str() + "\n";
        }
        where.push_back(line);
        if (include) {
          layers.push_back(std::move(layer));
          layer.clear();
          lines.insert(lines.end(), where.begin(), where.end());
          where.clear();
          end = next, tailLine = line + 1;
        }
      } else if (!l.empty() && !l.starts_with("//")) break;
      at = next, line += count;
    }
    std::string quoted;
    for (char c : path) {
      if (c == '\\' || c == '"') quoted += '\\';
      quoted += c;
    }
    tail = "#line " + std::to_string(tailLine) + " \"" + quoted + "\"\n" + text.drop_front(std::min(end, text.size())).str();
  }
};

class Layers {
  struct Group {
    std::vector<unsigned> units;
    size_t capacity = 0;
  };
  std::deque<Unit> &units;
  std::vector<LayeredFile> files;
  std::vector<int> results;  // a memory file for each unit
  std::vector<uint8_t> taken;
  std::vector<pid_t> roots;
  int ready[2] = {-1, -1};  // numbers of finished units
  unsigned jobs = 1;

  // ---------------------------------------- in the front-end processes

  struct Process {
    Layers &all;
    std::vector<unsigned> group;  // the files this process still stands for
    Clock::time_point start = Clock::now();
    clang::CompilerInstance *ci = nullptr;
    clang::CodeGenAction *action = nullptr;
    size_t depth = 0;
    bool last = false;    // the rest of the only file is in place
    bool refuse = false;  // the text asks for something that a layer cannot answer

    void next() {
      std::vector<std::vector<unsigned>> parts;
      std::map<std::string, size_t> by;
      for (unsigned f : group) {
        const auto &l = all.files[f].layers;
        if (depth >= l.size()) {
          parts.push_back({f});
          continue;
        }
        auto [it, fresh] = by.try_emplace(l[depth], parts.size());
        if (fresh) parts.push_back({f});
        else parts[it->second].push_back(f);
      }
      for (size_t i = 0; i + 1 < parts.size(); ++i) {
        pid_t p = fork();
        if (p < 0) continue;  // these files are compiled in the usual way
        if (p) continue;
        slots->takeAs(all.jobs);
        start = Clock::now();
        group = parts[i];
        return feed();
      }
      group = parts.back();
      feed();
    }
    // clang is about to read on after the last line of the main file: this is the next one.
    void feed() {
      const LayeredFile &f = all.files[group[0]];
      last = depth >= f.layers.size();
      const std::string &t = last ? f.tail : f.layers[depth];
      ++depth;
      auto *lexer = static_cast<clang::Lexer *>(ci->getPreprocessor().getCurrentFileLexer());
      memcpy(const_cast<char *>(lexer->getBufferLocation()), t.data(), t.size());
      if (last) {  // names that clang takes from the file
        std::string path = all.units[group[0]].args.back();
        ci->getCodeGenOpts().MainFileName = sys::path::filename(path).str();
        if (clang::CodeGenerator *g = action->getCodeGenerator(); g && g->GetModule()) {
          g->GetModule()->setModuleIdentifier(path);
          g->GetModule()->setSourceFileName(path);
        }
      }
    }
  };
  struct Watch : clang::PPCallbacks {
    Process &p;
    explicit Watch(Process &p) : p(p) {}
    void FileChanged(clang::SourceLocation l, FileChangeReason why, clang::SrcMgr::CharacteristicKind, clang::FileID) override {
      const clang::SourceManager &sm = p.ci->getSourceManager();
      if (why == ExitFile && !p.last && sm.getFileID(l) == sm.getMainFileID()) p.next();
    }
    void FileSkipped(const clang::FileEntryRef &, const clang::Token &, clang::SrcMgr::CharacteristicKind) override {
      if (!p.last && p.ci->getPreprocessor().isInPrimaryFile()) p.next();
    }
    void MacroExpands(const clang::Token &t, const clang::MacroDefinition &, clang::SourceRange, const clang::MacroArgs *) override {
      const clang::IdentifierInfo *i = t.getIdentifierInfo();
      if (i && (i->isStr("__BASE_FILE__") || i->isStr("__TIMESTAMP__"))) p.refuse = true;
    }
  };
  struct Action : clang::EmitLLVMOnlyAction {
    Process &p;
    Action(LLVMContext *c, Process &p) : EmitLLVMOnlyAction(c), p(p) {}
    bool BeginSourceFileAction(clang::CompilerInstance &ci) override {
      ci.getPreprocessor().addPPCallbacks(std::make_unique<Watch>(p));
      return true;
    }
  };

  // Plain bytes, for the same program at the other end.
  struct Out {
    std::string b;
    template <class T> void number(T v) { b.append(reinterpret_cast<const char *>(&v), sizeof v); }
    void bytes(const void *p, size_t n) { number<uint64_t>(n), b.append(static_cast<const char *>(p), n); }
    void text(StringRef s) { bytes(s.data(), s.size()); }
  };
  struct In {
    StringRef b;
    bool bad = false;
    template <class T> T number() {
      T v{};
      if (b.size() < sizeof v) return bad = true, v;
      memcpy(&v, b.data(), sizeof v);
      b = b.drop_front(sizeof v);
      return v;
    }
    StringRef text() {
      uint64_t n = number<uint64_t>();
      if (b.size() < n) return bad = true, StringRef();
      StringRef s = b.take_front(n);
      b = b.drop_front(n);
      return s;
    }
  };

  [[noreturn]] void run(Group g, const std::string &self, const BackendOptions &backend) {
    signal(SIGCHLD, SIG_IGN);  // no process waits for those it started
    close(ready[0]);
    slots->takeAs(jobs);
    Process p{*this, g.units};
    std::vector<const char *> args = units[g.units[0]].args;
    SmallString<128> main(sys::path::parent_path(args.back()));
    sys::path::append(main, "_clang_warp_layers.cc");
    args.back() = main.c_str();
    char *text = static_cast<char *>(malloc(g.capacity + 1));
    memset(text, '\n', g.capacity);
    text[g.capacity] = 0;

    std::string messages;
    raw_string_ostream os(messages);
    auto ctx = std::make_unique<LLVMContext>();
    ctx->setDiscardValueNames(true);
    clang::CompilerInstance ci;
    OptionDiagnostics diags(&os);
    bool ok = clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), args, *diags, self.c_str());
    std::unique_ptr<Module> m;
    if (ok) {
      ci.createDiagnostics(printer(os, ci));
      ci.setVerboseOutputStream(os);  // "1 warning generated."
      ci.getCodeGenOpts().DisableLLVMPasses = true;
      ci.getFrontendOpts().DisableFree = true;
      ci.getPreprocessorOpts().addRemappedFile(main, MemoryBuffer::getMemBuffer(StringRef(text, g.capacity), main).release());
      p.ci = &ci;
      Action action(ctx.get(), p);
      p.action = &action;
      ok = ci.ExecuteAction(action);
      m = action.takeModule();
    }
    // This process now is the front end of one file. Errors are left to the usual way, for the usual messages.
    if (ok && m && p.last && !p.refuse && p.group.size() == 1) {
      unsigned i = p.group[0];
      Unit &u = units[i];
      u.backend = backend;
      os.flush();
      u.diagnostics = original(messages, main, i);
      afterFront(u, std::move(m), since(p.start));
      write(i);
    }
    slots->giveAs(jobs);
    _exit(0);
  }
  // "In file included from <main>:3:" with the name and the line of the file.
  std::string original(StringRef messages, StringRef main, unsigned i) {
    std::string out;
    std::string from = (main + ":").str();
    for (;;) {
      size_t at = messages.find(from);
      if (at == StringRef::npos) return out + messages.str();
      out += messages.take_front(at).str() + units[i].args.back() + ":";
      messages = messages.drop_front(at + from.size());
      unsigned n = 0;
      StringRef digits = messages.take_while([](char c) { return isDigit(c); });
      if (!digits.getAsInteger(10, n) && n && n <= files[i].lines.size()) {
        out += std::to_string(files[i].lines[n - 1]);
        messages = messages.drop_front(digits.size());
      }
    }
  }
  void write(unsigned i) {
    const Unit &u = units[i];
    Out o;
    o.text(u.diagnostics);
    o.number(u.plan.nparts), o.number(u.plan.single);
    o.number<uint64_t>(u.plan.role.size());
    for (auto &r : u.plan.role) o.bytes(r.data(), r.size());
    o.bytes(u.plan.weight.data(), u.plan.weight.size() * sizeof(uint64_t));
    o.number<uint64_t>(u.plan.largest.size());
    for (auto &s : u.plan.largest) o.text(s);
    o.bytes(u.bitcode.data(), u.bitcode.size());
    o.number<uint64_t>(u.objects.size());
    for (auto &b : u.objects) o.bytes(b.data(), b.size());
    for (auto &e : u.errors) o.text(e);
    for (double d : {stats.front, stats.plan, stats.write, stats.opt, stats.codegen}) o.number(d);
    o.number(stats.insts), o.number(stats.imported), o.number(stats.parts), o.number(stats.promoted);
    for (size_t at = 0; at < o.b.size();) {
      ssize_t n = ::write(results[i], o.b.data() + at, o.b.size() - at);
      if (n <= 0) return;
      at += size_t(n);
    }
    if (::write(ready[1], &i, sizeof i) < 0) return;
  }

  // ---------------------------------------- in the main process

  bool read(unsigned i) {
    struct stat s;
    if (fstat(results[i], &s) || !s.st_size) return false;
    void *p = mmap(nullptr, size_t(s.st_size), PROT_READ, MAP_SHARED, results[i], 0);
    if (p == MAP_FAILED) return false;
    In in{StringRef(static_cast<char *>(p), size_t(s.st_size))};
    Unit &u = units[i];
    u.diagnostics = in.text().str();
    u.plan.nparts = in.number<unsigned>(), u.plan.single = in.number<bool>();
    auto count = [&] {
      uint64_t n = in.number<uint64_t>();
      if (n > in.b.size()) in.bad = true, n = 0;
      return n;
    };
    for (uint64_t n = count(); n; --n) {
      StringRef r = in.text();
      u.plan.role.emplace_back(r.bytes_begin(), r.bytes_end());
    }
    StringRef w = in.text();
    u.plan.weight.resize(w.size() / sizeof(uint64_t));
    memcpy(u.plan.weight.data(), w.data(), w.size());
    for (uint64_t n = count(); n; --n) u.plan.largest.push_back(in.text().str());
    StringRef b = in.text();
    u.bitcode.assign(b.begin(), b.end());
    uint64_t objects = count();
    for (uint64_t n = 0; n < objects; ++n) {
      StringRef o = in.text();
      u.objects.emplace_back(o.begin(), o.end());
    }
    for (uint64_t n = 0; n < objects; ++n) u.errors.push_back(in.text().str());
    {
      std::lock_guard<std::mutex> l(stats.m);
      for (double *d : {&stats.front, &stats.plan, &stats.write, &stats.opt, &stats.codegen}) *d += in.number<double>();
      stats.insts += in.number<uint64_t>(), stats.imported += in.number<uint64_t>();
      stats.parts += in.number<unsigned>(), stats.promoted += in.number<unsigned>();
    }
    munmap(p, size_t(s.st_size));
    return !in.bad;
  }

  // Files with the same options, the same directory and the same first layer.
  std::map<std::string, Group> findGroups() {
    std::map<std::string, Group> groups;
    files.resize(units.size());
    for (unsigned i = 0; i < units.size(); ++i) {
      const auto &a = units[i].args;
      std::string key;
      bool plain = true;
      for (size_t k = 0; k + 1 < a.size(); ++k) {
        StringRef s = a[k];
        if (s == "-main-file-name" || s == "-o" || s == "-dumpdir") {
          ++k;
          continue;
        }
        if (s == "-x" && StringRef(a[k + 1]) != "c++") plain = false;
        for (StringRef no : {"-debug-info-kind", "-dependency-file", "-include-pch", "-fmodules", "-ftime-trace", "-dwarf",
                             "-header-include-file", "-fcoverage-mapping", "-verify"})
          if (s.starts_with(no)) plain = false;
        key += s.str() + "\n";
      }
      auto text = plain ? MemoryBuffer::getFile(a.back()) : std::make_error_code(std::errc::invalid_argument);
      if (!text) continue;
      LayeredFile &f = files[i];
      f.read(a.back(), (*text)->getBuffer());
      if (f.layers.empty()) continue;
      Group &g = groups[key + "\n" + sys::path::parent_path(a.back()).str() + "\n" + f.layers[0]];
      size_t size = f.tail.size() + 2;
      for (auto &l : f.layers) size += l.size();
      g.capacity = std::max(g.capacity, size);
      g.units.push_back(i);
    }
    return groups;
  }

public:
  unsigned trees = 0, count = 0, again = 0;
  explicit Layers(std::deque<Unit> &units) : units(units) {}
  bool has(unsigned i) const { return !taken.empty() && taken[i]; }

  // For --warp-advise: how much of the text of all files would not be read again. readAfter[i][k] is what file i has read
  // after its k-th layer.
  uint64_t sharedText(ArrayRef<std::vector<uint64_t>> readAfter) {
    if (units.size() < 2 || units.size() > 400) return 0;
    uint64_t saved = 0;
    std::function<void(const std::vector<unsigned> &, size_t)> walk = [&](const std::vector<unsigned> &group, size_t depth) {
      if (group.size() < 2) return;
      std::map<std::string, std::vector<unsigned>> next;
      for (unsigned i : group)
        if (depth < files[i].layers.size()) next[files[i].layers[depth]].push_back(i);
      for (auto &[_, part] : next) {
        const auto &r = readAfter[part[0]];
        if (depth < r.size()) saved += (part.size() - 1) * (r[depth] - (depth ? r[depth - 1] : 0));
        walk(part, depth + 1);
      }
    };
    for (auto &[_, g] : findGroups()) walk(g.units, 0);
    return saved;
  }
  // Before any thread exists.
  void start(const std::string &self, unsigned threads) {
    jobs = threads;
    taken.assign(units.size(), 0);
    if (units.size() < 2 || units.size() > 400) return;
    std::map<std::string, Group> groups = findGroups();
    std::vector<Group *> shared;
    for (auto &[_, g] : groups)
      if (g.units.size() > 1) shared.push_back(&g);
    if (shared.empty() || pipe(ready)) return;
    void *shm = mmap(nullptr, sizeof(Slots) + jobs * sizeof(pid_t), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (shm == MAP_FAILED || sem_init(&static_cast<Slots *>(shm)->free, 1, jobs)) {
      close(ready[0]), close(ready[1]);
      return;
    }
    slots = static_cast<Slots *>(shm);
    slots->owner = getpid();
    results.assign(units.size(), -1);
    for (Group *g : shared)
      for (unsigned i : g->units) results[i] = memfd_create("clang-warp-front", MFD_CLOEXEC);
    for (Group *g : shared) {
      // What the back end needs to know depends on the options only.
      clang::CompilerInstance ci;
      OptionDiagnostics diags(nullptr);
      if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), units[g->units[0]].args, *diags, self.c_str())) continue;
      ci.createDiagnostics(new clang::IgnoringDiagConsumer);
      if (!ci.createTarget()) continue;
      BackendOptions backend = backendOptions(ci);
      pid_t p = fork();
      if (!p) run(*g, self, backend);
      if (p < 0) continue;
      roots.push_back(p);
      ++trees;
      for (unsigned i : g->units) taken[i] = 1, ++count, units[i].backend = backend;
    }
    close(ready[1]);
  }
  // Calls done(i, true) for each file as its front end finishes, then done(i, false) for those that did not work out.
  void collect(function_ref<void(unsigned, bool)> done) {
    std::vector<uint8_t> seen(units.size(), 0);
    unsigned i;
    for (;;) {
      pollfd ask{ready[0], POLLIN, 0};
      if (poll(&ask, 1, 500) <= 0) {
        slots->recover(jobs);
        continue;
      }
      ssize_t n = ::read(ready[0], &i, sizeof i);
      if (n < 0 && errno == EINTR) continue;
      if (n != sizeof i) break;
      if (i >= units.size() || !read(i)) continue;
      seen[i] = 1;
      done(i, true);
    }
    for (pid_t p : roots) waitpid(p, nullptr, 0);
    slots->recover(jobs);  // none of the processes is left
    for (unsigned k = 0; k < units.size(); ++k) {
      if (results[k] >= 0) close(results[k]);
      if (!taken[k] || seen[k]) continue;
      Unit &u = units[k];
      u.diagnostics.clear(), u.bitcode.clear(), u.objects.clear(), u.errors.clear();
      u.plan = Plan();
      ++again;
      done(k, false);
    }
    close(ready[0]);
  }
};
