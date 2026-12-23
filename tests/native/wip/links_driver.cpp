// Compiles a link grammar from a data directory and reads the sentences given on stdin, one per line.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#include "conforma/links.hpp"

namespace fs = std::filesystem;
using namespace conforma::links;

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  const fs::path root = argv[1];  // the directory holding <language>/
  const std::string language = argv[2];
  std::map<std::string, std::string> files;
  for (const auto& e : fs::recursive_directory_iterator(root / language)) {
    if (!e.is_regular_file()) continue;
    std::ifstream in(e.path(), std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    files[fs::relative(e.path(), root).generic_string()] = ss.str();
  }
  auto t0 = std::chrono::steady_clock::now();
  Grammar g = Grammar::compile(files, language);
  auto t1 = std::chrono::steady_clock::now();
  const std::string bytes = g.save();
  Grammar h = Grammar::load(bytes);
  auto t2 = std::chrono::steady_clock::now();
  std::fprintf(stderr, "compiled in %.0f ms: %zu words, %zu entries, %zu bytes; loaded in %.0f ms; same bytes: %d\n",
               std::chrono::duration<double, std::milli>(t1 - t0).count(), g.word_count(), g.entry_count(), bytes.size(),
               std::chrono::duration<double, std::milli>(t2 - t1).count(), h.save() == bytes ? 1 : 0);
  std::string line;
  const bool brief = argc > 3 && std::string(argv[3]) == "brief";
  const bool line_mode = argc > 3 && std::string(argv[3]) == "line";
  Options opts;
  if (argc > 4) opts.tries = std::stoul(argv[4]);
  if (argc > 5) opts.max_nulls = std::stoul(argv[5]);
  double total = 0;
  if (argc > 3 && std::string(argv[3]) == "setsall") {
    if (argc > 4) opts.max_work = std::stoul(argv[4]);
    if (argc > 5) opts.threads = std::stoul(argv[5]);
    std::stringstream all;
    all << std::cin.rdbuf();
    const std::string text = all.str();
    auto a = std::chrono::steady_clock::now();
    const auto rs = h.read_sets(text, opts);
    auto b = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(b - a).count();
    std::size_t words = 0, sure = 0, some = 0, out = 0, passes = 0, checked = 0, whole = 0, none = 0;
    for (const Reading& r : rs) {
      words += r.words.size();
      out += r.left_out.size();
      passes += r.passes;
      checked += r.checked;
      whole += r.whole;
      if (r.links.empty()) ++none;
      for (const ReadLink& l : r.links) {
        ++some;
        sure += l.sure;
      }
    }
    std::printf("%zu bytes, %zu parts, %zu words: %zu left out, %zu sure, %zu some links; %zu parts pass, %zu checked, %zu whole, %zu with no link; %.1f ms, %.2f KB/s\n",
                text.size(), rs.size(), words, out, sure, some, passes, checked, whole, none, ms, text.size() / ms);
    return 0;
  }
  if (argc > 3 && std::string(argv[3]) == "sets") {
    if (argc > 4) opts.max_work = std::stoul(argv[4]);
    if (argc > 5) opts.threads = std::stoul(argv[5]);
    while (std::getline(std::cin, line)) {
      auto a = std::chrono::steady_clock::now();
      const auto rs = h.read_sets(line, opts);
      auto b = std::chrono::steady_clock::now();
      const double ms = std::chrono::duration<double, std::milli>(b - a).count();
      total += ms;
      std::size_t words = 0, sure = 0, some = 0, out = 0;
      int passes = 1, whole = 1, checked = 1;
      std::string links;
      int n = 0;
      for (const Reading& r : rs) {
        words += r.words.size();
        out += r.left_out.size();
        passes = passes && r.passes;
        checked = checked && r.checked;
        whole = whole && r.whole;
        for (const ReadLink& l : r.links) {
          ++some;
          if (l.sure) {
            ++sure;
            links += std::to_string(l.left + n) + "-" + std::to_string(l.right + n) + ":" + l.label + " ";
          }
        }
        n += static_cast<int>(r.words.size());
      }
      std::printf("%zu words %zu parts | out %zu | sure %zu some %zu | passes %d checked %d whole %d | %.1f ms | %s\n", words, rs.size(), out, sure, some, passes, checked, whole, ms, links.c_str());
      std::fflush(stdout);
    }
    std::printf("total %.1f ms\n", total);
    return 0;
  }
  while (std::getline(std::cin, line)) {
    auto a = std::chrono::steady_clock::now();
    const auto ss = h.read(line, opts);
    auto b = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(b - a).count();
    total += ms;
    if (line_mode) {
      std::string words, links;
      int nulls = 0, n = 0;
      double cost = 0, count = 1;
      int passes = 1;
      for (const Sentence& s : ss) {
        for (const Link& l : s.links) {
          char buf[96];
          std::snprintf(buf, sizeof buf, "%d-%d:%s:%.3f ", l.left + n, l.right + n, l.label.c_str(), l.share);
          links += buf;
        }
        for (const Word& w : s.words) words += w.form + " ";
        n += static_cast<int>(s.words.size());
        nulls += s.nulls;
        cost += s.cost;
        count *= s.linkages;
        passes = passes && s.passes;
      }
      std::printf("%s| %d | %.3f | %.0f | %zu | %.1f | %d | %s\n", words.c_str(), nulls, cost, count, ss.size(), ms, passes, links.c_str());
      std::fflush(stdout);
      continue;
    }
    for (const Sentence& s : ss) {
      std::printf("== nulls=%d cost=%.2f linkages=%.0f whole=%d passes=%d %.1f ms\n", s.nulls, s.cost, s.linkages, s.whole ? 1 : 0, s.passes ? 1 : 0, ms);
      if (brief) continue;
      for (std::size_t i = 0; i < s.words.size(); ++i) {
        const Word& w = s.words[i];
        std::printf("  %zu %s%s", i, w.form.c_str(), w.guessed ? "[guess]" : "");
        for (std::size_t k = 0; k < w.entries.size() && k < 3; ++k) std::printf(" %s:%.2f", w.entries[k].c_str(), w.shares[k]);
        std::printf("\n");
      }
      for (const Link& l : s.links) {
        if (l.share < 0.2) continue;
        std::printf("  %s(%s, %s) %.2f%s\n", l.label.c_str(), s.words[l.left].form.c_str(), s.words[l.right].form.c_str(), l.share,
                    l.head == 1 ? " <" : l.head == -1 ? " >" : "");
      }
    }
  }
  std::fprintf(stderr, "read in %.0f ms\n", total);
}
