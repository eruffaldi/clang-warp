// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// Shared standard headers for C++ (--warp-share-headers). Included once, by clang-warp.cpp.
//
// The files of one command usually include the same standard headers. This finds the ones that the program names,
// compiles them once to a precompiled header with their common template instances, and keeps it in a cache directory.
// A file that defines macros before its first #include does not use it. A file that fails with it is compiled again
// without it, so its errors are clang's own.

#pragma once

struct HeaderScan {
  std::vector<std::string> dirs;  // -I and the like, from the command line
  std::set<std::string> seen, standard;
  bool libcxx = false;    // LLVM's library, not GNU's
  bool reserved = false;  // the program sets a macro that configures the standard library

  static bool isStandard(StringRef n) {
    static const std::set<StringRef> names = {
        "algorithm", "any", "array", "atomic", "barrier", "bit", "bitset", "charconv", "chrono", "compare", "complex",
        "concepts", "condition_variable", "deque", "exception", "execution", "expected", "filesystem", "format",
        "forward_list", "fstream", "functional", "future", "initializer_list", "iomanip", "ios", "iosfwd", "iostream",
        "istream", "iterator", "latch", "limits", "list", "locale", "map", "memory", "memory_resource", "mutex", "new",
        "numbers", "numeric", "optional", "ostream", "queue", "random", "ranges", "ratio", "regex", "scoped_allocator",
        "semaphore", "set", "shared_mutex", "source_location", "span", "sstream", "stack", "stdexcept", "stop_token",
        "streambuf", "string", "string_view", "system_error", "thread", "tuple", "type_traits", "typeindex", "typeinfo",
        "unordered_map", "unordered_set", "utility", "valarray", "variant", "vector", "version", "cctype", "cerrno",
        "cfloat", "climits", "clocale", "cmath", "csignal", "cstdarg", "cstddef", "cstdint", "cstdio", "cstdlib",
        "cstring", "ctime", "cwchar", "cwctype"};
    return names.count(n) != 0;
  }
  // Returns false if the file defines something before its first #include.
  bool file(const std::string &path) {
    if (!seen.insert(path).second || seen.size() > 4000) return true;
    auto buf = MemoryBuffer::getFile(path);
    if (!buf) return true;
    bool included = false, plain = true;
    StringRef rest = (*buf)->getBuffer();
    while (!rest.empty()) {
      StringRef line;
      std::tie(line, rest) = rest.split('\n');
      line = line.ltrim();
      if (!line.consume_front("#")) continue;
      line = line.ltrim();
      if (line.consume_front("define") || line.consume_front("undef")) {
        StringRef name = line.ltrim().take_while([](char c) { return isAlnum(c) || c == '_'; });
        if (name.starts_with(libcxx ? "_LIBCPP_" : "_GLIBCXX_") || name.starts_with("__STDC_")
            || name.ends_with("_SOURCE") || name == "_FILE_OFFSET_BITS" || name == "NDEBUG")
          reserved = true;
        if (!included) plain = false;
        continue;
      }
      if (!line.consume_front("include")) continue;
      included = true;
      line = line.ltrim();
      if (line.empty() || (line[0] != '<' && line[0] != '"')) continue;
      bool quoted = line[0] == '"';
      StringRef name = line.drop_front().take_until([&](char c) { return c == (quoted ? '"' : '>'); });
      if (!quoted && isStandard(name)) {
        standard.insert(name.str());
        continue;
      }
      if (quoted) {
        SmallString<256> p(sys::path::parent_path(path));
        sys::path::append(p, name);
        if (sys::fs::exists(p)) {
          file(std::string(p));
          continue;
        }
      }
      for (const std::string &d : dirs) {
        SmallString<256> p(d);
        sys::path::append(p, name);
        if (!sys::fs::exists(p)) continue;
        file(std::string(p));
        break;
      }
    }
    return plain;
  }
};

// The cc1 arguments that decide what a header means: all but the names of this file and its output.
std::vector<std::string> commonArguments(const Unit &u, std::string &input) {
  std::vector<std::string> v;
  for (size_t i = 0; i < u.args.size(); ++i) {
    StringRef a = u.args[i];
    if (i + 1 < u.args.size() && (a == "-main-file-name" || a == "-o" || a == "-dependency-file" || a == "-MT")) ++i;
    else if (a == "-emit-obj" || a == "-MP" || a == "-sys-header-deps") continue;
    else if (i + 1 == u.args.size()) input = a.str();
    else v.push_back(a.str());
  }
  return v;
}

std::string cacheDirectory() {
  if (const char *d = std::getenv("CLANG_WARP_CACHE")) return d;
  SmallString<256> p;
  if (!sys::path::cache_directory(p)) return "";
  sys::path::append(p, "clang-warp");
  return std::string(p);
}

bool makeHeader(const std::vector<std::string> &common, const std::set<std::string> &headers, const std::string &pch,
                const std::string &self) {
  std::string source = pch + ".hpp", temporary = pch + "." + std::to_string(getpid());
  {
    std::error_code ec;
    raw_fd_ostream f(source, ec);
    if (ec) return false;
    for (const std::string &h : headers)
      f << "#if __has_include(<" << h << ">)\n#include <" << h << ">\n#endif\n";
  }
  std::vector<const char *> args;
  for (size_t i = 0; i < common.size(); ++i) {
    if (common[i] == "-x" && i + 1 < common.size()) {
      ++i;
      continue;
    }
    args.push_back(common[i].c_str());
  }
  for (const char *a : {"-emit-pch", "-fpch-instantiate-templates", "-o"}) args.push_back(a);
  args.push_back(temporary.c_str());
  for (const char *a : {"-x", "c++-header"}) args.push_back(a);
  args.push_back(source.c_str());
  clang::CompilerInstance ci;
  IntrusiveRefCntPtr<clang::DiagnosticOptions> dopts(new clang::DiagnosticOptions);
  IntrusiveRefCntPtr<clang::DiagnosticIDs> ids(new clang::DiagnosticIDs);
  clang::DiagnosticsEngine diags(ids, dopts, new clang::IgnoringDiagConsumer);
  if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), args, diags, self.c_str())) return false;
  ci.createDiagnostics(new clang::IgnoringDiagConsumer);
  clang::GeneratePCHAction action;
  bool ok = ci.ExecuteAction(action) && !sys::fs::rename(temporary, pch);
  if (!ok) sys::fs::remove(temporary);
  return ok;
}

std::vector<std::string> sharedInUse;
void dropSharedHeaders() {
  for (const std::string &p : sharedInUse) sys::fs::remove(p);
}

// Gives every suitable C++ file the shared header.
void shareHeaders(std::deque<Unit> &units, const std::string &self) {
  std::string input, dir = cacheDirectory();
  if (dir.empty() || sys::fs::create_directories(dir)) return;
  std::map<std::vector<std::string>, std::vector<std::pair<Unit *, std::string>>> groups;
  for (Unit &u : units) {
    auto common = commonArguments(u, input);
    bool cxx = false, taken = false;
    for (size_t i = 0; i + 1 < common.size(); ++i) {
      cxx |= common[i] == "-x" && common[i + 1] == "c++";
      taken |= common[i] == "-include-pch" || common[i] == "-include" || StringRef(common[i]).starts_with("-fmodule");
    }
    if (cxx && !taken) groups[common].push_back({&u, input});
  }
  for (auto &[common, files] : groups) {
    if (files.size() < 3) continue;
    HeaderScan scan;
    scan.libcxx = is_contained(common, "-stdlib=libc++");
    for (size_t i = 0; i + 1 < common.size(); ++i)
      if (common[i] == "-I" || common[i] == "-iquote" || common[i] == "-isystem") scan.dirs.push_back(common[i + 1]);
    std::vector<Unit *> suitable;
    for (auto &[u, path] : files)
      if (scan.file(path)) suitable.push_back(u);
    if (scan.reserved || scan.standard.empty() || suitable.size() < 3) continue;
    SHA1 h;
    h.update(LLVM_VERSION_STRING);
    for (const std::string &a : common) h.update(a), h.update("\n");
    for (const std::string &n : scan.standard) h.update(n), h.update(" ");
    std::string pch = dir + "/" + toHex(ArrayRef<uint8_t>(h.final()).take_front(12), true) + ".pch";
    bool ready = sys::fs::exists(pch);
    if (!ready) ready = makeHeader(common, scan.standard, pch, self);
    if (!ready) continue;
    for (Unit *u : suitable) u->sharedHeader = pch;
    sharedInUse.push_back(pch);
    stats.shared += unsigned(suitable.size());
  }
}
