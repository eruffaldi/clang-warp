// Part of clang-warp, under the Apache License v2.0 with LLVM Exceptions.
// See LICENSE for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// --warp-front-core: a core of its own for the front end of a streamed file. Included once, by clang-warp.cpp.
//
// The front end is the one part that cannot be split. This keeps it on the fastest core, and the other threads away
// from that core and its hyperthread until the front end is done. Under a hypervisor (WSL) a virtual processor may
// move between real cores, so there this may help less, or not at all.

#pragma once

class FrontCore {
  cpu_set_t all, core;
  int cpu = -1;
  std::string how;

  static bool pin(pthread_t t, const cpu_set_t &s) { return pthread_setaffinity_np(t, sizeof s, &s) == 0; }
  static uint64_t number(const std::string &path) {
    uint64_t n = 0;
    if (auto b = MemoryBuffer::getFile(path, false, false, true)) (void)(*b)->getBuffer().trim().getAsInteger(10, n);
    return n;
  }
  static std::string sys(int c) { return "/sys/devices/system/cpu/cpu" + std::to_string(c); }

  // Only for the processor this thread runs on: 2 performance core, 1 efficient core, 0 not known.
  static unsigned kind() {
    unsigned a, b, c, d;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d) || !(d >> 15 & 1)) return 0;
    if (!__get_cpuid_count(0x1a, 0, &a, &b, &c, &d)) return 0;
    return a >> 24 == 0x40 ? 2 : a >> 24 == 0x20 ? 1 : 0;
  }
  // Time of a fixed chain of multiplications: about 0.1 ms.
  static double probe() {
    double best = 1;
    for (int i = 0; i < 3; ++i) {
      auto t = Clock::now();
      uint64_t x = 1;
      for (int k = 0; k < 40000; ++k) {
        x = x * 6364136223846793005u + 1442695040888963407u;
        asm volatile("" : "+r"(x));
      }
      best = std::min(best, since(t));
    }
    return best;
  }

public:
  // Call it on a thread that may be moved around. False if there is nothing to choose.
  bool find() {
    if (sched_getaffinity(0, sizeof all, &all) || CPU_COUNT(&all) < 3) return false;
    struct Seen { int cpu; unsigned kind; uint64_t rank; };
    std::vector<Seen> seen;
    for (int c = 0; c < CPU_SETSIZE; ++c) {
      if (!CPU_ISSET(c, &all)) continue;
      cpu_set_t one;
      CPU_ZERO(&one);
      CPU_SET(c, &one);
      if (!pin(pthread_self(), one)) continue;
      uint64_t rank = number(sys(c) + "/cpu_capacity");
      if (!rank) rank = number(sys(c) + "/cpufreq/cpuinfo_max_freq");
      seen.push_back({c, kind(), rank});
    }
    if (seen.empty()) return false;
    auto top = *std::max_element(seen.begin(), seen.end(), [](const Seen &a, const Seen &b) {
      return std::pair(a.kind, a.rank) < std::pair(b.kind, b.rank);
    });
    double best = 1;
    for (const Seen &s : seen) {  // among equals, the one that is fastest now
      if (s.kind != top.kind || s.rank != top.rank) continue;
      cpu_set_t one;
      CPU_ZERO(&one);
      CPU_SET(s.cpu, &one);
      if (!pin(pthread_self(), one)) continue;
      if (double t = probe(); t < best) best = t, cpu = s.cpu;
    }
    pin(pthread_self(), all);
    if (cpu < 0) return false;
    how = top.kind == 2 ? "a performance core" : top.rank ? "the highest rated" : "the fastest in a short test";

    CPU_ZERO(&core);
    CPU_SET(cpu, &core);
    if (auto b = MemoryBuffer::getFile(sys(cpu) + "/topology/thread_siblings_list", false, false, true)) {
      SmallVector<StringRef, 4> parts;
      (*b)->getBuffer().trim().split(parts, ',');
      for (StringRef p : parts) {
        auto [from, to] = p.split('-');
        unsigned a = 0, z = 0;
        if (from.getAsInteger(10, a)) continue;
        if (to.empty() || to.getAsInteger(10, z)) z = a;
        for (; a <= z && a < CPU_SETSIZE; ++a) CPU_SET(a, &core);
      }
    }
    cpu_set_t rest;
    CPU_XOR(&rest, &all, &core);
    CPU_AND(&rest, &rest, &all);
    if (!CPU_COUNT(&rest)) return cpu = -1, false;
    return true;
  }
  // On the front end's own thread.
  void take(ArrayRef<pthread_t> threads) {
    cpu_set_t rest, one;
    CPU_XOR(&rest, &all, &core);
    CPU_AND(&rest, &rest, &all);
    for (pthread_t t : threads)
      if (!pthread_equal(t, pthread_self())) pin(t, rest);
    CPU_ZERO(&one);
    CPU_SET(cpu, &one);
    pin(pthread_self(), one);
  }
  void release(ArrayRef<pthread_t> threads) {
    for (pthread_t t : threads) pin(t, all);
  }
  std::string text() const { return cpu < 0 ? "none to choose" : "CPU " + std::to_string(cpu) + ", " + how; }
};
