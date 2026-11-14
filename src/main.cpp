#include "cli/args.hpp"
#include "cli/run.hpp"

#include <cstdio>

int main(int argc, char** argv) {
  const auto parsed = pi::cli::parse_args(argc, argv);
  if (!parsed.error.empty()) {
    std::fprintf(stderr, "pith: %s\n", parsed.error.c_str());
    return 2;
  }
  return pi::cli::run_cli(parsed.options);
}
