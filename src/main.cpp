// conforma - command-line driver.
#include <cstdio>
#include <string>

#include "conforma/common.hpp"

int main(int argc, char** argv) {
  const std::string command = argc > 1 ? argv[1] : "help";
  if (command == "version" || command == "--version") {
    std::printf("conforma %s\n", conforma::kVersion);
    return 0;
  }
  std::printf("conforma %s\nusage: conforma version\n", conforma::kVersion);
  return command == "help" || command == "--help" ? 0 : 2;
}
