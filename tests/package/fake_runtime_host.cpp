// Stands in for xenon_runtime_host: records how it was started, checks that
// the files it was given exist, and ends the way XENON_TEST_OUTCOME says.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "support/utf8_path.hpp"
#include "xenon/core/json.hpp"

namespace fs = std::filesystem;
using xenon::core::JsonValue;
using xenon::tool_support::path_text;
using xenon::tool_support::text_path;

int main(int argc, char** argv) {
  if (argc != 3 || std::string(argv[1]) != "--launch-config") return 90;
  std::ifstream in(text_path(argv[2]), std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  JsonValue launch;
  if (!JsonValue::parse(text, launch)) return 91;
  for (const char* key : {"sessionDir", "contentPath", "modulePath", "nativeExtensionPath", "savePath", "screenshotsPath"})
    if (!fs::exists(text_path(launch.get_string(key)))) return 92;

  const auto variable = [](const char* name) {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
    const char* value = std::getenv(name);
    return std::string(value ? value : "");
  };
  const auto session = text_path(launch.get_string("sessionDir"));
  auto seen = JsonValue::make_object();
  seen.set("launch", launch).set("frameRate", variable("GAME_FRAME_RATE")).set("folder", path_text(fs::current_path()));
  std::ofstream(session / "seen.json", std::ios::binary) << seen.dump(2);

  const auto outcome = variable("XENON_TEST_OUTCOME");
  if (outcome == "crash") return 77;
  auto status = JsonValue::make_object();
  status.set("stateName", outcome == "fail" ? "failed" : "stopped").set("lastError", outcome == "fail" ? "No graphics card" : "");
  std::ofstream(session / "status.json", std::ios::binary) << status.dump();
  return outcome == "fail" ? 1 : 0;
}
