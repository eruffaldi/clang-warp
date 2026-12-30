// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Measuring prototype: front ends of many C++ files as a tree of processes. clang reads a common start once; where files
// part, the process forks, and each child goes on with its own text in the memory of the parent.
//   layers <mode> <jobs> <out dir> <list> <clang options>...
//   mode: none (every file from the start), exact (common starts), std (standard headers first, see the design)
//   list: one file a line: path, then its standard headers in the order to use, separated by tabs
#include <map>
#include <semaphore.h>
#include <set>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include "clang/CodeGen/CodeGenAction.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/Frontend/Utils.h"
#include "clang/Lex/PPCallbacks.h"
#include "clang/Lex/Preprocessor.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/VirtualFileSystem.h"
using namespace llvm;

struct File {
  std::string path, tail;           // the text after the layers
  std::vector<std::string> layers;  // each ends with an #include line
};
static std::vector<File> files;
static sem_t *slots;
static std::string outDir;
static size_t capacity;

// The lines up to the last #include before anything that is not a directive or a comment.
static void split(File &f, StringRef text) {
  size_t at = 0, end = 0;
  unsigned line = 1, tailLine = 1;
  std::string layer;
  while (at < text.size()) {
    size_t e = text.find('\n', at);
    if (e == StringRef::npos) e = text.size();
    StringRef l = text.slice(at, e).trim();
    size_t next = e + 1;
    unsigned lines = 1;
    if (l.starts_with("/*")) {
      size_t c = text.find("*/", text.find("/*", at) + 2);
      if (c == StringRef::npos) break;
      size_t nl = text.find('\n', c);
      if (nl == StringRef::npos || !text.slice(c + 2, nl).trim().empty()) break;
      lines = unsigned(text.slice(at, nl + 1).count('\n'));
      next = nl + 1;
    } else if (l.empty() || l.starts_with("//")) {
    } else if (l.starts_with("#") && !l.ends_with("\\")) {
      StringRef d = l.drop_front().ltrim();
      if (d.starts_with("if") || d.starts_with("el") || d.starts_with("endif") || l.contains("__LINE__")) break;
      if (size_t c = l.find("//"); c != StringRef::npos) l = l.take_front(c).rtrim();
      if (size_t c = l.find("/*"); c != StringRef::npos) {
        if (!l.ends_with("*/")) break;
        l = l.take_front(c).rtrim();
      }
      layer += l.str() + "\n";
      if (d.starts_with("include")) {
        f.layers.push_back(layer);
        layer.clear();
        end = next, tailLine = line + 1;
      }
    } else break;
    at = next, line += lines;
  }
  f.tail = "#line " + std::to_string(tailLine) + " \"" + f.path + "\"\n" + text.drop_front(std::min(end, text.size())).str();
}

struct Tree : clang::PPCallbacks {
  clang::Preprocessor &pp;
  std::vector<unsigned> &group;  // the files that this process still stands for
  size_t depth = 0;
  std::vector<pid_t> &kids;
  Tree(clang::Preprocessor &pp, std::vector<unsigned> &g, std::vector<pid_t> &k) : pp(pp), group(g), kids(k) {}
  // The main file has nothing more to read. Adds the next layer, or forks.
  void next() {
    std::map<std::string, std::vector<unsigned>> by;
    std::vector<std::vector<unsigned>> parts;
    for (unsigned f : group)
      if (depth < files[f].layers.size()) by[files[f].layers[depth]].push_back(f);
      else parts.push_back({f});
    for (auto &[_, g] : by) parts.push_back(g);
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
      pid_t p = fork();
      if (p == 0) {
        kids.clear();
        while (sem_wait(slots)) {}
        group = parts[i];
        return feed();
      }
      if (p < 0) _exit(3);
      kids.push_back(p);
    }
    group = parts.back();
    feed();
  }
  void feed() {
    const File &f = files[group[0]];
    const std::string &t = depth < f.layers.size() ? f.layers[depth] : f.tail;
    auto *lexer = static_cast<clang::Lexer *>(pp.getCurrentFileLexer());
    memcpy(const_cast<char *>(lexer->getBufferLocation()), t.data(), t.size());
    done = depth >= f.layers.size();
    ++depth;
  }
  bool done = false;
  void FileChanged(clang::SourceLocation l, FileChangeReason why, clang::SrcMgr::CharacteristicKind, clang::FileID) override {
    if (why == ExitFile && !done && pp.getSourceManager().getFileID(l) == pp.getSourceManager().getMainFileID()) next();
  }
  void FileSkipped(const clang::FileEntryRef &, const clang::Token &, clang::SrcMgr::CharacteristicKind) override {
    if (!done && pp.isInPrimaryFile()) next();
  }
};

struct Action : clang::EmitLLVMOnlyAction {
  std::vector<unsigned> &group;
  std::vector<pid_t> &kids;
  Action(LLVMContext *c, std::vector<unsigned> &g, std::vector<pid_t> &k) : EmitLLVMOnlyAction(c), group(g), kids(k) {}
  bool BeginSourceFileAction(clang::CompilerInstance &ci) override {
    ci.getPreprocessor().addPPCallbacks(std::make_unique<Tree>(ci.getPreprocessor(), group, kids));
    return true;
  }
};

static int run(std::vector<unsigned> group, const std::vector<const char *> &options) {
  std::vector<pid_t> kids;
  std::string main = sys::path::parent_path(files[group[0]].path).str() + "/_layers_main.cc";
  std::vector<const char *> args{"clang"};
  args.insert(args.end(), options.begin(), options.end());
  args.push_back("-c");
  args.push_back(main.c_str());
  auto memory = IntrusiveRefCntPtr<vfs::InMemoryFileSystem>(new vfs::InMemoryFileSystem);
  char *text = static_cast<char *>(malloc(capacity + 1));
  memset(text, '\n', capacity);
  text[capacity] = 0;
  memory->addFileNoOwn(main, 0, MemoryBufferRef(StringRef(text, capacity), main));
  auto fs = IntrusiveRefCntPtr<vfs::OverlayFileSystem>(new vfs::OverlayFileSystem(vfs::getRealFileSystem()));
  fs->pushOverlay(memory);
  LLVMContext ctx;
  ctx.setDiscardValueNames(true);
  clang::CompilerInstance ci;
  auto diags = clang::CompilerInstance::createDiagnostics(new clang::DiagnosticOptions, new clang::TextDiagnosticPrinter(errs(), new clang::DiagnosticOptions));
  clang::CreateInvocationOptions io;
  io.Diags = diags, io.VFS = fs;
  auto inv = clang::createInvocation(args, io);
  if (!inv) return 2;
  ci.setInvocation(std::move(inv));
  ci.createDiagnostics();
  ci.createFileManager(fs);
  ci.getCodeGenOpts().DisableLLVMPasses = true;
  ci.getFrontendOpts().DisableFree = true;
  int bad = 0;
  std::unique_ptr<Module> m;
  Action action(&ctx, group, kids);
  bool ok = ci.ExecuteAction(action);
  m = action.takeModule();
  const std::string &path = files[group[0]].path;
  if (ok && m) {
    std::error_code ec;
    raw_fd_ostream os(outDir + "/" + std::to_string(group[0]) + ".bc", ec);
    WriteBitcodeToFile(*m, os);
  } else errs() << "FAILED " << path << "\n", bad = 1;
  sem_post(slots);
  for (pid_t k : kids) {
    int s;
    if (waitpid(k, &s, 0) < 0 || s) bad = 1;
  }
  outs().flush(), errs().flush();
  _exit(bad);
}

int main(int argc, char **argv) {
  InitializeNativeTarget();
  InitializeNativeTargetAsmParser();
  std::string mode = argv[1];
  int jobs = atoi(argv[2]);
  outDir = argv[3];
  auto list = cantFail(errorOrToExpected(MemoryBuffer::getFile(argv[4])));
  std::vector<const char *> options(argv + 5, argv + argc);
  SmallVector<StringRef, 0> rows;
  list->getBuffer().split(rows, '\n', -1, false);
  for (StringRef r : rows) {
    SmallVector<StringRef, 0> c;
    r.split(c, '\t');
    File f;
    f.path = c[0].str();
    auto text = cantFail(errorOrToExpected(MemoryBuffer::getFile(f.path)));
    if (mode == "std")
      for (size_t i = 1; i < c.size(); ++i) f.layers.push_back("#include \"" + c[i].str() + "\"\n");
    if (mode == "none") f.tail = "#line 1 \"" + f.path + "\"\n" + text->getBuffer().str();
    else split(f, text->getBuffer());
    size_t n = f.tail.size() + 1;
    for (auto &l : f.layers) n += l.size();
    capacity = std::max(capacity, n);
    files.push_back(std::move(f));
  }
  slots = static_cast<sem_t *>(mmap(nullptr, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  sem_init(slots, 1, jobs);
  std::map<std::string, std::vector<unsigned>> dirs;
  for (unsigned i = 0; i < files.size(); ++i)
    if (mode == "none") dirs[std::to_string(i)] = {i};
    else dirs[sys::path::parent_path(files[i].path).str()].push_back(i);
  std::vector<pid_t> kids;
  for (auto &[_, g] : dirs) {
    pid_t p = fork();
    if (!p) {
      while (sem_wait(slots)) {}
      run(g, options);
    }
    kids.push_back(p);
  }
  int bad = 0;
  for (pid_t k : kids) {
    int s;
    waitpid(k, &s, 0);
    bad |= s != 0;
  }
  return bad;
}
