#!/bin/bash
# C++ files that start alike, read together (--warp-layers): the objects and the messages must be the usual ones, byte for byte.
# usage: tests/layers.sh <clang-warp++>
w=$(realpath -s "$1"); t=$(mktemp -d); trap 'rm -rf $t' EXIT; cd "$t"; bad=0
check() { if [ "$2" = 0 ]; then echo "ok   $1"; else echo "FAIL $1"; bad=1; fi; }
# same <name> <files read together> <files again> <options and files...>
same() {
  local n=$1 want="layers: $2 files read in .* $3 again"; shift 3
  rm -rf A B; mkdir A B
  (cd A; "$w" -c "$@" 2>err; echo $? >rc)
  (cd B; "$w" --warp-layers -c "$@" 2>err; echo $? >rc)
  diff -r A B >/dev/null; check "$n" $?
  [ "$(cat A/rc)" = 0 ] && (cd B; "$w" --warp-layers --warp-time -c "$@" 2>&1 | grep -q "$want"; check "$n: $want" $?; exit $bad) || [ "$(cat A/rc)" != 0 ] || bad=1
}
mkdir s; cat >s/h.h <<'E2'
#include <iostream>
#include <vector>
inline int shared(int x) { std::vector<int> v(x, 2); int s = 0; for (int i : v) s += i; return s; }
static int perFile = shared(3);
E2
printf '#ifndef G\n#define G\nstruct Guard { int a = 1; };\n#endif\n' >s/guard.h
printf '#pragma once\ninline int once() { return __LINE__; }\n' >s/once.h
printf 'inline const char *base() { return __BASE_FILE__; }\n' >s/base.h
printf '#ifdef M\ninline int m() { return M; }\n#else\ninline int m() { return -1; }\n#endif\n' >s/m.h
printf 'inline int warns(int x) { int unusedInHeader; return x; }\n' >s/warns.h
cat >s/a.cc <<'E2'
// comment

#include "h.h"
#include <map>   // for m
#include "guard.h"
#include "once.h"
static std::map<int, int> m{{1, 2}};
int fa() { std::cout << __FILE__ << __LINE__ << perFile << once(); return m[1] + shared(3); }
E2
cat >s/b.cc <<'E2'
/* two
   lines */
#include "h.h"
#include "guard.h"
#include "guard.h"
#include "once.h"
#include "once.h"
  #  include <string> /* spaces */
#if 1
#include <set>
#endif
static int unusedHere;
int fb() { std::string s("x"); std::cout << __FILE__ << __LINE__ << __COUNTER__ << s << perFile; return Guard().a; }
E2
printf '#include "h.h"\n#define M 7\n#include "m.h"\nint fc() { return m(); }' >s/c.cc
printf '#include "h.h"\n#include "m.h"\n#include "warns.h"\nint fd() { return m() + warns(1); }\n' >s/d.cc
printf '#include "h.h"\r\n#include "m.h"\r\n\r\nint fe() { return m() + __LINE__; }\r\n' >s/e.cc
printf '#include "h.h"\n#define T(x) \\\n  x\n#include "m.h"\nint ff() { return T(__LINE__); }\n' >s/f.cc
printf '#include "h.h"\n' >s/g.cc
all=(s/a.cc s/b.cc s/c.cc s/d.cc s/e.cc s/f.cc s/g.cc)
f=("${all[@]/#/$t/}")
for o in -O0 "-O2 -Wall -Wextra" "-O3 -std=c++20 --warp-pipeline=full"; do same "seven files, $o" 7 0 $o "${f[@]}"; done
same "one processor" 7 0 -O2 -j1 "${f[@]}"
same "other names in the same directory only" 2 0 -O2 "$t/s/a.cc" "$t/s/g.cc"
printf '#include "h.h"\nint broken( { return 1; }\n' >s/x.cc
printf '#include "h.h"\n#include "not-there.h"\nint y;\n' >s/y.cc
same "an error in one file, a missing header in another" 4 2 -O2 "${f[@]:0:2}" "$t/s/x.cc" "$t/s/y.cc"
printf '#include "h.h"\n#include "base.h"\nconst char *z() { return base(); }\n' >s/z.cc
same "__BASE_FILE__ in a header" 3 1 -O2 "${f[@]:0:2}" "$t/s/z.cc"
same "warnings as errors" 7 2 -O2 -Wall -Werror "${f[@]}"
# A process of the front end is killed: its files are compiled in the usual way.
rm -rf A B; mkdir A B; (cd A; "$w" -c -O2 "${f[@]}" 2>/dev/null)
for j in 1 4; do for s in 0.05 0.15 0.25; do
  (cd B; exec timeout 60 "$w" --warp-layers -c -O2 -j$j --warp-time "${f[@]}" 2>err) & p=$!
  sleep $s; for k in $(pgrep -P "$(pgrep -P $p)"); do kill -9 $k; done
  wait $p; r=$?; (cd B; for o in *.o; do cmp -s $o ../A/$o || exit 1; done); [ $? = 0 ] && [ $r = 0 ] && grep -q 'in the usual way' B/err; check "a front end is killed after $s s, -j$j" $?
done; done
exit $bad
