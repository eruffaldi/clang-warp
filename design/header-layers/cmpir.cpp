#include <map>
#include <string>
#include <set>
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"
using namespace llvm;
#include "../../src/ir-check.h"
int main(int c, char **v) {
  Definitions d[2];
  for (int i = 0; i < 2; ++i) {
    LLVMContext x; SMDiagnostic e;
    auto m = parseIRFile(v[i + 1], e, x);
    if (!m) return errs() << "cannot read " << v[i + 1] << "\n", 2;
    d[i] = definitions(*m, NameMap());
  }
  unsigned miss = 0, extra = 0, diff = 0; std::string names;
  for (auto &[n, x] : d[0]) {
    if (StringRef(n).contains("_GLOBAL__sub_I")) continue;
    auto it = d[1].find(n);
    if (it == d[1].end()) { ++miss; if (names.size() < 6000) names += " -" + n; }
    else if (it->second.hash != x.hash) { ++diff; if (names.size() < 6000) names += " ~" + n; }
  }
  for (auto &[n, x] : d[1]) if (!d[0].count(n) && !StringRef(n).contains("_GLOBAL__sub_I")) ++extra;
  outs() << d[0].size() << " " << miss << " " << extra << " " << diff << names << "\n";
}
