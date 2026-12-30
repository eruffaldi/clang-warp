// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// What differs between LLVM 18 and LLVM 23. Included once, by clang-warp.cpp.

#pragma once

#if LLVM_VERSION_MAJOR != 18 && LLVM_VERSION_MAJOR != 23
#error "clang-warp is written for LLVM 18 and 23"
#endif

// A diagnostics engine for reading options, with its own settings.
class OptionDiagnostics {
#if LLVM_VERSION_MAJOR == 18
  IntrusiveRefCntPtr<clang::DiagnosticOptions> options{new clang::DiagnosticOptions};
  clang::DiagnosticOptions *forClang() { return options.get(); }
#else
  std::unique_ptr<clang::DiagnosticOptions> options{new clang::DiagnosticOptions};
  clang::DiagnosticOptions &forClang() { return *options; }
#endif
  std::optional<clang::DiagnosticsEngine> engine;

public:
  explicit OptionDiagnostics(raw_ostream *os, bool colors = false) {
#if LLVM_VERSION_MAJOR == 18
    options->ShowColors = colors;
#else
    options->setShowColors(colors ? clang::ShowColorsKind::On : clang::ShowColorsKind::Off);
#endif
    clang::DiagnosticConsumer *to;
    if (os) to = new clang::TextDiagnosticPrinter(*os, forClang());
    else to = new clang::IgnoringDiagConsumer;
    engine.emplace(IntrusiveRefCntPtr<clang::DiagnosticIDs>(new clang::DiagnosticIDs), forClang(), to);
  }
  clang::DiagnosticsEngine &operator*() { return *engine; }
};

inline clang::TextDiagnosticPrinter *printer(raw_ostream &os, clang::CompilerInstance &ci) {
#if LLVM_VERSION_MAJOR == 18
  return new clang::TextDiagnosticPrinter(os, &ci.getDiagnosticOpts());
#else
  return new clang::TextDiagnosticPrinter(os, ci.getDiagnosticOpts());
#endif
}

#if LLVM_VERSION_MAJOR == 18
using TripleArg = StringRef;
using ExternalDecl = clang::VarDecl;
inline OptimizationLevel sizeLevel(unsigned size) { return size == 2 ? OptimizationLevel::Oz : OptimizationLevel::Os; }
#else
using TripleArg = Triple;
using ExternalDecl = clang::DeclaratorDecl;
// Attributes of the functions ask for small code; clang uses these passes too.
inline OptimizationLevel sizeLevel(unsigned) { return OptimizationLevel::O2; }
#endif

inline std::unique_ptr<clang::CodeGenerator> codeGenerator(clang::CompilerInstance &ci, StringRef file, LLVMContext &context) {
#if LLVM_VERSION_MAJOR == 18
  return std::unique_ptr<clang::CodeGenerator>(
      clang::CreateLLVMCodeGen(ci.getDiagnostics(), file, &ci.getVirtualFileSystem(), ci.getHeaderSearchOpts(),
                               ci.getPreprocessorOpts(), ci.getCodeGenOpts(), context));
#else
  return clang::CreateLLVMCodeGen(ci, file, context);
#endif
}

inline std::string moduleAsm(const Module &m) {
#if LLVM_VERSION_MAJOR == 18
  return m.getModuleInlineAsm();
#else
  std::string text;
  for (const auto &f : m.getModuleInlineAsm()) text += f.Asm;
  return text;
#endif
}

#if LLVM_VERSION_MAJOR == 18
inline void ignoreDiagnostic(const DiagnosticInfo &, void *) {}
#else
inline void ignoreDiagnostic(const DiagnosticInfo *, void *) {}
#endif
