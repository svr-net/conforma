// The file of a saved space (src/space_file.cpp): a writer that cannot open or write its
// file keeps the first failure, a file of another version and a commit of the wrong length
// are refused by a scan.
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "conforma/space_file.hpp"
#include "test_framework.hpp"

using namespace conforma;

namespace {

std::string temp_file(const std::string& name) {
  return (std::filesystem::temp_directory_path() / ("conforma_cov_d_" + std::to_string(::getpid()) + "_" + name)).string();
}

}  // namespace

TEST(cov_d_space, a_writer_that_cannot_open_its_file_says_why) {
  spacefile::Writer w;
  CHECK(!w.open("/no/such/directory/space", true));
  CHECK(!w.ok());
  CHECK(w.why().find("cannot create /no/such/directory/space") == 0);
  // The first failure is kept.
  CHECK(!w.record(spacefile::kCommit, spacefile::Out{}));
  CHECK(w.why().find("cannot create") == 0);
}

TEST(cov_d_space, a_writer_on_a_full_device_cannot_write_a_long_record) {
  // /dev/full takes the header into the buffer, then refuses a record too long to buffer.
  spacefile::Writer w;
  CHECK(w.open("/dev/full", false));
  spacefile::Out big;
  for (int i = 0; i < 20000; ++i) big.u64(static_cast<std::uint64_t>(i));
  CHECK(!w.record(spacefile::kCommit, big));
  CHECK_EQ(w.why().find("cannot write /dev/full"), std::size_t{0});
  CHECK(!w.close(false));
}

TEST(cov_d_space, a_scan_refuses_another_version_and_a_short_commit) {
  const std::string path = temp_file("version");
  {
    spacefile::Writer w;
    CHECK(w.open(path, true));
    spacefile::Out four;
    four.u32(7);
    CHECK(w.record(spacefile::kCommit, four));  // a commit holds 8 bytes, not 4
    spacefile::Out more;
    more.u32(1);
    CHECK(w.record(spacefile::kCommit, more));
    CHECK(w.close(false));
  }
  spacefile::Scan scan;
  std::string why;
  CHECK(!spacefile::scan(path, scan, why));
  CHECK_MSG(why.find("the commit at byte 16 has the wrong length") != std::string::npos, why);
  // Version 2 in the header.
  std::FILE* f = std::fopen(path.c_str(), "r+b");
  CHECK(f != nullptr);
  std::fseek(f, 8, SEEK_SET);
  const unsigned char two[4] = {2, 0, 0, 0};
  CHECK_EQ(std::fwrite(two, 1, 4, f), std::size_t{4});
  std::fclose(f);
  why.clear();
  CHECK(!spacefile::scan(path, scan, why));
  CHECK_MSG(why.find("is a saved space of version 2; this build reads version 1") != std::string::npos, why);
  std::filesystem::remove(path);
}
