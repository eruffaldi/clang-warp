// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// --warp-advise: looks at the files of a command and says which options suit them. Included once, by clang-warp.cpp.
// Nothing is compiled and no program is run. C files go through the front end, and their IR is counted; C++ files only
// through the preprocessor, to see how much of their text a common start holds.
//
// The advice comes from the measurements in measured.h:
//   --warp-stream   if it paid for the program whose largest file holds a similar part of the whole, with similar threads
//   --warp-layers   if it paid for the program whose files have a similar part of their text in common
//   -flto           for the fastest program whenever it applies: of all modes it was never far behind clang
// What the sources do not tell, and is not guessed: how much speed a program loses with the default passes, and what -flto
// gains. Loops, calls, calls between files, arithmetic and bit operations were all tried; none of them sorts the programs.

#pragma once

#include "measured.h"

struct Features {
  unsigned files = 0;
  bool cxx = false;
  uint64_t insts = 0;      // IR, not optimized
  double largest = 0;      // share of the largest file: of the IR, or of the text read for C++
  uint64_t text = 0;       // bytes read by the preprocessor, for C++
  double common = 0;       // share of them that --warp-layers would not read again
};

// What one file contributes.
struct FileFacts {
  bool ok = false;
  uint64_t insts = 0, text = 0;
  std::vector<uint64_t> readAfter;          // text read after each #include of the file itself
};

// Counts the text of every file that the preprocessor enters.
struct TextCounter : clang::PPCallbacks {
  clang::CompilerInstance &ci;
  FileFacts &f;
  TextCounter(clang::CompilerInstance &ci, FileFacts &f) : ci(ci), f(f) {}
  void FileChanged(clang::SourceLocation l, FileChangeReason why, clang::SrcMgr::CharacteristicKind, clang::FileID from) override {
    const clang::SourceManager &sm = ci.getSourceManager();
    clang::FileID id = sm.getFileID(l);
    if (why == EnterFile)
      if (auto e = sm.getFileEntryRefForID(id)) f.text += uint64_t(e->getSize());
    if (why == ExitFile && id == sm.getMainFileID() && sm.getFileEntryForID(from)) f.readAfter.push_back(f.text);
  }
  void FileSkipped(const clang::FileEntryRef &, const clang::Token &, clang::SrcMgr::CharacteristicKind) override {
    if (ci.getPreprocessor().isInPrimaryFile()) f.readAfter.push_back(f.text);
  }
};
struct TextAction : clang::PreprocessOnlyAction {
  FileFacts &f;
  explicit TextAction(FileFacts &f) : f(f) {}
  bool BeginSourceFileAction(clang::CompilerInstance &ci) override {
    ci.getPreprocessor().addPPCallbacks(std::make_unique<TextCounter>(ci, f));
    return true;
  }
};

void look(Unit &u, const std::string &self, bool cxx, FileFacts &f) {
  raw_string_ostream os(u.diagnostics);
  LLVMContext ctx;
  ctx.setDiscardValueNames(true);
  clang::CompilerInstance ci;
  OptionDiagnostics diags(&os);
  if (!clang::CompilerInvocation::CreateFromArgs(ci.getInvocation(), u.args, *diags, self.c_str())) return;
  ci.createDiagnostics(printer(os, ci));
  ci.setVerboseOutputStream(os);
  ci.getCodeGenOpts().DisableLLVMPasses = true;
  ci.getFrontendOpts().DisableFree = false;
  if (cxx) {
    TextAction action(f);
    f.ok = ci.ExecuteAction(action);
    return;
  }
  clang::EmitLLVMOnlyAction action(&ctx);
  bool ok = ci.ExecuteAction(action);
  std::unique_ptr<Module> m = action.takeModule();
  if (!ok || !m) return;
  f.insts = m->getInstructionCount();
  f.ok = true;
}

// The measured program closest in what decides, and in threads.
const Measured *closest(const Features &a, double Measured::*by, double value, double Measured::*time) {
  const Measured *best = nullptr;
  auto far = [&](const Measured &m) { return std::abs(m.*by - value) + 0.1 * std::abs(std::log(double(m.threads) / opts.jobs)); };
  for (const Measured &m : measured)
    if (m.cxx == a.cxx && m.*time != 0 && (!best || far(m) < far(*best))) best = &m;
  return best;
}

std::string percent(double v) {
  std::string s;
  raw_string_ostream(s) << format("%.0f%%", std::abs(v));
  return s;
}

int advise(std::deque<Unit> &units, const std::string &self, const std::string &noWhole) {
  Features a;
  a.files = unsigned(units.size());
  bool debug = false, slow = false, depends = false;
  for (const Unit &u : units)
    for (size_t i = 0; i + 1 < u.args.size(); ++i) {
      StringRef s = u.args[i];
      if (s == "-x" && StringRef(u.args[i + 1]).starts_with("c++")) a.cxx = true;
      debug |= s.starts_with("-debug-info-kind");
      depends |= s == "-dependency-file";
      slow |= s == "-O0" || s == "-O1";
    }
  std::vector<FileFacts> facts(units.size());
  {
    Pool pool(opts.jobs);
    for (size_t i = 0; i < units.size(); ++i)
      pool.addFrontEnd([&, i] { look(units[i], self, a.cxx, facts[i]); });
    pool.wait();
  }
  bool ok = true;
  for (size_t i = 0; i < units.size(); ++i)
    if (!facts[i].ok) errs() << units[i].diagnostics, ok = false;
  if (!ok) return 1;

  uint64_t most = 0;
  for (auto &f : facts) {
    a.insts += f.insts, a.text += f.text;
    most = std::max(most, a.cxx ? f.text : f.insts);
  }
  a.largest = double(most) / double(std::max<uint64_t>(a.cxx ? a.text : a.insts, 1));
  if (a.cxx && a.text) {
    std::vector<std::vector<uint64_t>> readAfter;
    for (auto &f : facts) readAfter.push_back(f.readAfter);
    a.common = double(Layers(units).sharedText(readAfter)) / double(a.text);
  }

  raw_ostream &o = outs();
  std::string build, program = "--warp-pipeline=full";  // the options to advise
  std::string why, whyProgram;
  raw_string_ostream w(why), wp(whyProgram);
  auto about = [&](const Measured *m) { return std::string(m->name) + ", " + std::to_string(m->threads) + " threads"; };
  // Said when the closest program is not close.
  auto unsure = [](bool far) { return far ? " No measured program is close to this one: try it." : ""; };
  if (a.cxx) {
    const Measured *m = closest(a, &Measured::common, a.common, &Measured::layers);
    double gain = 100 * (1 - m->layers / m->normal);
    w << "The files share " << percent(100 * a.common) << " of the text they read. ";
    if (gain >= 10 && a.files > 1) {
      build = "--warp-layers", program += " --warp-layers";
      w << "With " << percent(100 * m->common) << " (" << about(m) << "), --warp-layers made the build " << percent(gain)
        << " shorter, with the same objects.";
    } else {
      w << "--warp-layers needs more: with " << percent(100 * m->common) << " (" << about(m) << ") it gained nothing clear.";
    }
    w << unsure(a.files > 1 && std::abs(m->common - a.common) > 0.15);
    wp << "The passes are clang's own. Not measured on C++ programs yet.";
  } else {
    const Measured *m = closest(a, &Measured::largest, a.largest, &Measured::stream);
    double gain = 100 * (1 - m->stream / m->normal);
    w << "The largest file holds " << percent(100 * a.largest) << " of the program. ";
    if (gain >= 10) {
      build = "--warp-stream";
      w << "With " << percent(100 * m->largest) << " (" << about(m) << "), --warp-stream made the build " << percent(gain)
        << " shorter than the default, and the program ran " << percent(m->runStream) << " more instructions than with clang.";
    } else {
      w << "With " << percent(100 * m->largest) << " (" << about(m) << "), --warp-stream "
        << (gain > 2 ? "gained only " + percent(gain) : gain < -2 ? "was " + percent(gain) + " slower" : std::string("gained nothing"))
        << ", so the default is better.";
    }
    w << unsure(std::abs(m->largest - a.largest) > 0.15);
    if (a.files == 1) {
      wp << "The passes are clang's own. With a single file there is nothing for -flto to join.";
    } else if (!noWhole.empty()) {
      wp << "The passes are clang's own. -flto does not apply: " << noWhole << ".";
    } else {
      program = "-flto";
      double low = none, high = 0;
      for (const Measured &m : measured)
        if (m.whole != 0) low = std::min(low, m.whole / m.full), high = std::max(high, m.whole / m.full);
      wp << format("The build took %.1f to %.1f times that of --warp-pipeline=full, which is the next best.", low, high);
    }
  }

  if (opts.adviseRow) {  // for bench/evaluate.sh
    o << format("%d\t%u\t%u\t%llu\t%.2f\t%.2f\t", a.cxx, opts.jobs, a.files, (unsigned long long)a.insts, a.largest, a.common)
      << (build.empty() ? "default" : build) << "\t" << program << "\n";
    return 0;
  }
  o << "clang-warp: " << a.files << (a.cxx ? " C++" : " C") << (a.files == 1 ? " file, " : " files, ");
  if (a.cxx) o << a.text / 1000000 << " MB of text read";
  else o << a.insts << " IR instructions";
  o << ", " << opts.jobs << " threads. Nothing was compiled.\n\n"
    << "Fastest build:    " << (build.empty() ? "the default options" : build) << "\n  " << why << "\n\n"
    << "Fastest program:  " << program << "\n  " << whyProgram << "\n\n";
  // The sources do not tell where in these ranges a program will be.
  auto range = [&](const char *mode, double Measured::*run) {
    std::map<std::string, double> by;
    for (const Measured &m : measured)
      if (m.*run != none) by[m.name] = m.*run;
    double low = none, high = -none;
    unsigned close = 0;
    for (auto &[_, v] : by) low = std::min(low, v), high = std::max(high, v), close += v < 3.5;
    o << format("  %-22s %+3.0f%% to %+3.0f%%; at most 3%% more in %u of %u\n", mode, low, high, close, unsigned(by.size()));
  };
  o << "Instructions that the C programs measured so far run, against clang -O3:\n";
  range("the default options", &Measured::runNormal);
  range("--warp-stream", &Measured::runStream);
  range("--warp-pipeline=full", &Measured::runFull);
  range("-flto", &Measured::runWhole);
  o << "The sources do not tell where a program will fall. To know, run bench/evaluate.sh on it.\n";
  if (slow) o << "\nEverything was measured with -O3; with -O0 or -O1 this says little.\n";
  if (a.cxx && (debug || depends)) o << "\n--warp-layers does not work with " << (debug ? "-g" : "-MD") << ".\n";
  return 0;
}
