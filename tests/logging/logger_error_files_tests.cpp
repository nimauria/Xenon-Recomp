#include <algorithm>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "xenon/logging/logger.hpp"

using xenon::logging::Level;
using xenon::logging::Logger;

namespace {

std::vector<std::string> read_lines(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

}  // namespace

int main() {
  auto& logger = Logger::instance();
  // Keep the default stdout/stderr writer quiet: these tests only read files.
  logger.set_sink([](Level, std::string_view, std::string_view) {});

  const auto root = std::filesystem::temp_directory_path() / "xenon_logger_error_files_test";
  std::filesystem::remove_all(root);
  const auto directory = root / "errors" / "2026-10-30_20-15-02";

  // Every category gets its own file; only entries at the minimum level or
  // above are written; each line carries a UTC timestamp and the level.
  assert(logger.set_error_directory(directory.string(), Level::Warning));
  const auto before = logger.error_file_lines();
  logger.log(Level::Error, "gpu", "draw failed: pixel shader 0x1234 did not compile");
  logger.log(Level::Warning, "filesystem", "game:\\missing.bin was not found");
  logger.log(Level::Info, "gpu", "routine message, below the minimum");
  logger.log(Level::Fatal, "gpu", "device removed");
  logger.log(Level::Error, "", "no category");
  logger.log(Level::Error, "xam/content", "odd characters in a category");
  assert(logger.error_file_lines() - before == 5u);

  const auto gpu = read_lines(directory / "gpu.log");
  assert(gpu.size() == 2u);
  assert(gpu[0].find(" error: draw failed: pixel shader 0x1234 did not compile") != std::string::npos);
  assert(gpu[1].find(" fatal: device removed") != std::string::npos);
  // "2026-10-30T20:15:02.123Z error: ..." - an ISO-8601 UTC stamp first.
  assert(gpu[0].size() > 24u && gpu[0][4] == '-' && gpu[0][10] == 'T' && gpu[0][23] == 'Z');

  const auto filesystem = read_lines(directory / "filesystem.log");
  assert(filesystem.size() == 1u && filesystem[0].find(" warning: game:\\missing.bin") != std::string::npos);
  assert(read_lines(directory / "general.log").size() == 1u);
  assert(Logger::error_file_name("xam/content") == "xam_content.log");
  assert(read_lines(directory / "xam_content.log").size() == 1u);

  // Closing stops the writes; reopening appends rather than truncating.
  assert(logger.set_error_directory(""));
  logger.log(Level::Error, "gpu", "after closing");
  assert(read_lines(directory / "gpu.log").size() == 2u);
  assert(logger.set_error_directory(directory.string(), Level::Error));
  logger.log(Level::Warning, "gpu", "below the new minimum");
  logger.log(Level::Error, "gpu", "appended");
  assert(read_lines(directory / "gpu.log").size() == 3u);

  // A directory that cannot be created leaves nothing open.
  std::ofstream(root / "a_file") << "x";
  assert(!logger.set_error_directory((root / "a_file" / "sub").string()));
  logger.log(Level::Error, "gpu", "not written anywhere");
  assert(read_lines(directory / "gpu.log").size() == 3u);

  // record() writes the file only: the sink (and so the console) never sees
  // it, and it shares the level filter.
  const auto recorded = root / "errors" / "2026-10-30_21-00-00";
  assert(logger.set_error_directory(recorded.string()));
  assert(logger.error_directory() == recorded.string());
  int sink_calls = 0;
  logger.set_sink([&](Level, std::string_view, std::string_view) { ++sink_calls; });
  logger.record(Level::Error, "guest", "trap 0 at 0x82001234");
  logger.record(Level::Info, "guest", "below the minimum");
  assert(sink_calls == 0);
  auto guest = read_lines(recorded / "guest.log");
  assert(guest.size() == 1u && guest[0].find(" error: trap 0 at 0x82001234") != std::string::npos);
  logger.log(Level::Error, "guest", "through log()");
  assert(sink_calls == 1 && read_lines(recorded / "guest.log").size() == 2u);

  // A repeated entry is counted, not repeated: written the first time, at the
  // 10th, 100th and 1000th, and its exact total when the files close. A
  // different message, level or category counts separately.
  for (int i = 0; i < 2345; ++i) logger.record(Level::Warning, "audio", "underrun");
  logger.record(Level::Error, "audio", "underrun");
  logger.record(Level::Warning, "audio", "a different problem");
  auto audio = read_lines(recorded / "audio.log");
  assert(audio.size() == 6u);
  assert(audio[0].find("happened") == std::string::npos);
  assert(audio[1].find(" warning: underrun (happened 10 times)") != std::string::npos);
  assert(audio[2].find("(happened 100 times)") != std::string::npos);
  assert(audio[3].find("(happened 1000 times)") != std::string::npos);
  assert(audio[4].find(" error: underrun") != std::string::npos);
  assert(audio[5].find(" warning: a different problem") != std::string::npos);
  // Closing writes the total of what was counted since its last line, once, and
  // nothing for an entry whose last line already said its count. A new run
  // starts counting again.
  assert(logger.set_error_directory(recorded.string()));
  audio = read_lines(recorded / "audio.log");
  assert(audio.size() == 7u);
  assert(audio[6].find(" warning: underrun (happened 2345 times in total)") != std::string::npos);
  logger.record(Level::Warning, "audio", "underrun");
  assert(read_lines(recorded / "audio.log").back().find("happened") == std::string::npos);

  // The default console writer counts the same way; a sink gets every entry.
  {
    logger.set_error_directory("");
    logger.set_sink({});
    std::ostringstream console;
    auto* const previous = std::cout.rdbuf(console.rdbuf());
    for (int i = 0; i < 25; ++i) logger.log(Level::Warning, "gpu", "same draw");
    std::cout.rdbuf(previous);
    const auto text = console.str();
    assert(std::count(text.begin(), text.end(), '\n') == 2);
    assert(text.find("same draw (happened 10 times)") != std::string::npos);
    int delivered = 0;
    logger.set_sink([&](Level, std::string_view, std::string_view) { ++delivered; });
    for (int i = 0; i < 25; ++i) logger.log(Level::Warning, "gpu", "same draw");
    assert(delivered == 25);
  }

  // Each category file stops at its byte limit, and says so once.
  const auto limited = root / "errors" / "2026-10-30_21-10-00";
  assert(logger.set_error_directory(limited.string(), Level::Warning, 400u));
  for (int i = 0; i < 50; ++i) {
    logger.record(Level::Error, "filesystem", "NtCreateFile failed: 'game:\\file" +
                                                  std::to_string(i) + ".bin'");
  }
  const auto filesystem_limited = read_lines(limited / "filesystem.log");
  assert(filesystem_limited.size() >= 2u && filesystem_limited.size() < 10u);
  assert(filesystem_limited.back().find("reached its size limit") != std::string::npos);
  assert(std::filesystem::file_size(limited / "filesystem.log") <= 400u + 128u);
  logger.record(Level::Error, "gpu", "another category is unaffected");
  assert(read_lines(limited / "gpu.log").size() == 1u);

  logger.set_error_directory("");
  logger.set_sink({});
  std::filesystem::remove_all(root);
  std::cout << "logger error file tests passed" << std::endl;
  return 0;
}
