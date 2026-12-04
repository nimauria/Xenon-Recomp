// Investigation probe logs (xenon/logging/probe_log.hpp): off unless enabled,
// truncated by the first record of a run, and capped per file per run.

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <system_error>

#include "xenon/logging/probe_log.hpp"

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void test_disabled_probes_write_nothing(const std::filesystem::path& file) {
  xenon::logging::set_probe_logs_enabled(false);
  xenon::logging::append_probe_log(file.string().c_str(), "never %d\n", 1);
  assert(!std::filesystem::exists(file));
}

// Regression: probe logs alone must not turn on the probes that copy and hash
// whole front buffers; in AC6 they were a sixth of the backend thread's time in
// every probe-log run, distorting what the run measured.
void test_frontbuffer_hash_probes_need_their_own_switch() {
  xenon::logging::set_probe_logs_enabled(true);
  assert(!xenon::logging::frontbuffer_hash_probes_enabled());
  xenon::logging::set_frontbuffer_hash_probes(true);
  assert(xenon::logging::frontbuffer_hash_probes_enabled());
  xenon::logging::set_probe_logs_enabled(false);
  assert(!xenon::logging::frontbuffer_hash_probes_enabled());
  xenon::logging::set_frontbuffer_hash_probes(false);
}

void test_first_record_of_a_run_replaces_an_earlier_file(const std::filesystem::path& file) {
  { std::ofstream(file) << "left over from an earlier run\n"; }
  xenon::logging::set_probe_logs_enabled(true);
  xenon::logging::append_probe_log(file.string().c_str(), "first %s\n", "record");
  xenon::logging::append_probe_log(file.string().c_str(), "second %d\n", 2);
  assert(read_file(file) == "first record\nsecond 2\n");
}

// Regression: records were cut at 1023 characters, so a longer one lost its end
// and its newline. AC6's 23 Nov diagnostic run left perf_frame.log as one line
// of half a million characters.
void test_long_records_are_written_whole(const std::filesystem::path& directory) {
  xenon::logging::set_probe_logs_enabled(true);
  const auto file = (directory / "long_record.log").string();
  std::string expected;
  for (const std::size_t length : {1022u, 1023u, 1024u, 5000u}) {
    const std::string text(length, 'z');
    xenon::logging::append_run_log(file.c_str(), "%s end\n", text.c_str());
    xenon::logging::append_probe_log(file.c_str(), "%s end %d\n", text.c_str(), 7);
    expected += text + " end\n" + text + " end 7\n";
  }
  assert(read_file(file) == expected);
}

void test_each_file_is_capped(const std::filesystem::path& file) {
  xenon::logging::set_probe_logs_enabled(true);
  const std::string line(1000, 'x');
  const auto records = xenon::logging::kProbeLogByteLimit / (line.size() + 1) + 100;
  for (std::uint64_t i = 0; i < records; ++i)
    xenon::logging::append_probe_log(file.string().c_str(), "%s\n", line.c_str());
  const auto size = std::filesystem::file_size(file);
  assert(size <= xenon::logging::kProbeLogByteLimit + 64);
  const auto text = read_file(file);
  assert(text.ends_with("[probe log truncated: per-run limit reached]\n"));
}

// A file can carry its own cap: a small one truncates early, and a raised one
// (frame_timeline.log) keeps writing past the default instead of stopping at
// frame ~15500 of a long run. Zero restores the default.
void test_per_file_limit(const std::filesystem::path& directory) {
  xenon::logging::set_probe_logs_enabled(true);
  const auto small = (directory / "small_limit.log").string();
  xenon::logging::set_probe_log_limit(small.c_str(), 2000);
  assert(xenon::logging::probe_log_limit(small.c_str()) == 2000u);
  // 99 bytes a record does not divide the 2000-byte cap, so a record crosses
  // it and the truncation marker is written (an exact fit would stop silently).
  const std::string line(98, 'y');
  for (int i = 0; i < 100; ++i) xenon::logging::append_probe_log(small.c_str(), "%s\n", line.c_str());
  assert(std::filesystem::file_size(small) <= 2000u + 64u);
  assert(read_file(small).ends_with("[probe log truncated: per-run limit reached]\n"));

  const auto big = (directory / "raised_limit.log").string();
  const auto limit = xenon::logging::kProbeLogByteLimit + (std::uint64_t{1} << 20);
  xenon::logging::set_probe_log_limit(big.c_str(), limit);
  const std::string wide(1000, 'z');
  const auto records = xenon::logging::kProbeLogByteLimit / (wide.size() + 1) + 500;
  for (std::uint64_t i = 0; i < records; ++i)
    xenon::logging::append_probe_log(big.c_str(), "%s\n", wide.c_str());
  assert(std::filesystem::file_size(big) == records * (wide.size() + 1));
  assert(std::filesystem::file_size(big) > xenon::logging::kProbeLogByteLimit);
  assert(!read_file(big).ends_with("truncated: per-run limit reached]\n"));

  xenon::logging::set_probe_log_limit(big.c_str(), 0);
  assert(xenon::logging::probe_log_limit(big.c_str()) == xenon::logging::kProbeLogByteLimit);
}

void test_limit_from_megabytes_text() {
  using xenon::logging::byte_limit_from_megabytes_text;
  constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
  assert(byte_limit_from_megabytes_text(nullptr, 64) == 64 * kMiB);
  assert(byte_limit_from_megabytes_text("", 64) == 64 * kMiB);
  assert(byte_limit_from_megabytes_text("256", 64) == 256 * kMiB);
  assert(byte_limit_from_megabytes_text("0", 64) == 64 * kMiB);
  assert(byte_limit_from_megabytes_text("12x", 64) == 64 * kMiB);
  assert(byte_limit_from_megabytes_text("-5", 64) == 64 * kMiB);
  assert(byte_limit_from_megabytes_text("99999999999999999999", 64) == 65536 * kMiB);
}

// The runtime host sends a run's probes to its run folder: a bare file name
// then lands there (created if missing), and a new run starts every file
// afresh.
void test_probes_follow_the_directory(const std::filesystem::path& directory) {
  xenon::logging::set_probe_logs_enabled(true);
  const auto run = directory / "errors" / "2026-10-30_21-00-00" / "probes";
  xenon::logging::set_probe_log_directory(run.string());
  assert(xenon::logging::probe_log_directory() == run.string());
  xenon::logging::append_probe_log("routed_diag.log", "in the run %d\n", 1);
  assert(read_file(run / "routed_diag.log") == "in the run 1\n");
  assert(!std::filesystem::exists("routed_diag.log"));

  xenon::logging::set_probe_log_directory(run.string());  // unchanged: keeps appending
  xenon::logging::append_probe_log("routed_diag.log", "still %d\n", 2);
  assert(read_file(run / "routed_diag.log") == "in the run 1\nstill 2\n");

  const auto next = directory / "errors" / "2026-10-30_21-05-00" / "probes";
  xenon::logging::set_probe_log_directory(next.string());
  xenon::logging::append_probe_log("routed_diag.log", "next run\n");
  assert(read_file(next / "routed_diag.log") == "next run\n");
  assert(read_file(run / "routed_diag.log") == "in the run 1\nstill 2\n");

  xenon::logging::set_probe_log_directory("");
  assert(xenon::logging::probe_log_directory().empty());
}

// Regression: a probe file stays open for the run, so a record costs a write,
// not a file open and close under the lock every probe writer shares (AC6's
// main thread waited 63 ms in an NtResumeThread that logged a line, and lost
// a startup race to the thread it resumed). Every record still reaches the
// file as it is written, readable while the file is open, and a new run
// directory releases the old files.
void test_open_probe_files_keep_every_record_and_release_on_a_new_run(
    const std::filesystem::path& directory) {
  xenon::logging::set_probe_logs_enabled(true);
  const auto run = directory / "kept_open" / "probes";
  xenon::logging::set_probe_log_directory(run.string());
  std::string expected;
  for (int i = 0; i < 20000; ++i) {
    xenon::logging::append_probe_log("kept_diag.log", "record %d\n", i);
    expected += "record " + std::to_string(i) + "\n";
    if (i == 0 || i == 9999) assert(read_file(run / "kept_diag.log") == expected);
  }
  assert(read_file(run / "kept_diag.log") == expected);
  // The next run's directory closes this run's files: they can be removed.
  xenon::logging::set_probe_log_directory((directory / "after_kept_open").string());
  std::error_code error;
  assert(std::filesystem::remove(run / "kept_diag.log", error) && !error);
  xenon::logging::set_probe_log_directory("");
}

// Regression (xenon_write_trap_tests): turning probe logging off releases the
// open files, so their directory can be removed, and a record after it is
// turned back on appends instead of truncating what the run already wrote.
void test_disabling_probes_releases_files_and_keeps_records(
    const std::filesystem::path& directory) {
  const auto run = directory / "toggled";
  xenon::logging::set_probe_log_directory(run.string());
  xenon::logging::set_probe_logs_enabled(true);
  xenon::logging::append_probe_log("toggled_diag.log", "before\n");
  xenon::logging::set_probe_logs_enabled(false);
  std::error_code error;
  const auto copy = directory / "toggled_copy.log";
  assert(std::filesystem::copy_file(run / "toggled_diag.log", copy, error) && !error);
  assert(std::filesystem::remove(run / "toggled_diag.log", error) && !error);
  assert(std::filesystem::copy_file(copy, run / "toggled_diag.log", error) && !error);
  xenon::logging::set_probe_logs_enabled(true);
  xenon::logging::append_probe_log("toggled_diag.log", "after\n");
  assert(read_file(run / "toggled_diag.log") == "before\nafter\n");
  xenon::logging::set_probe_logs_enabled(false);
  std::filesystem::remove_all(run, error);
  assert(!error && !std::filesystem::exists(run));
  xenon::logging::set_probe_log_directory("");
}

}  // namespace

int main() {
  std::cout << "Testing probe logs...\n";
  const auto directory = std::filesystem::temp_directory_path() / "xenon_probe_log_tests";
  std::filesystem::remove_all(directory);
  std::filesystem::create_directories(directory);
  test_disabled_probes_write_nothing(directory / "disabled_diag.log");
  test_frontbuffer_hash_probes_need_their_own_switch();
  test_first_record_of_a_run_replaces_an_earlier_file(directory / "fresh_diag.log");
  test_long_records_are_written_whole(directory);
  test_each_file_is_capped(directory / "capped_diag.log");
  test_per_file_limit(directory);
  test_limit_from_megabytes_text();
  test_probes_follow_the_directory(directory);
  test_open_probe_files_keep_every_record_and_release_on_a_new_run(directory);
  test_disabling_probes_releases_files_and_keeps_records(directory);
  xenon::logging::set_probe_logs_enabled(false);
  std::filesystem::remove_all(directory);
  std::cout << "All probe log tests passed!\n";
  return 0;
}
