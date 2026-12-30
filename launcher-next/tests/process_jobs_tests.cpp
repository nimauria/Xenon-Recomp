// Preparation and developer jobs against a fixture executable, and the launch configuration.
#include "application/launcher_service.hpp"
#include "core/developer_tools.hpp"
#include "core/multiplayer.hpp"
#include "platform/process.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
using namespace xenon::launcher_next;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}
template <class Operation> void rejects(Operation operation, const char *message) {
  bool failed = false;
  try {
    operation();
  } catch (const std::exception &) {
    failed = true;
  }
  check(failed, message);
}
std::string utf8(const fs::path &path) {
  const auto value = path.u8string();
  return {value.begin(), value.end()};
}
Json request(LauncherService &service, const std::string &command, Json payload) {
  return service.request(
      {{"id", "test"}, {"version", 1}, {"command", command}, {"payload", payload}});
}
Json action(LauncherService &service, const std::string &name, Json data = Json::object()) {
  return request(service, "launcher.action", {{"action", name}, {"data", data}});
}
Json require(LauncherService &service, const std::string &name, Json data = Json::object()) {
  auto result = action(service, name, data);
  if (!result.at("ok"))
    throw std::runtime_error(name + ": " + result.at("error").at("message").get<std::string>());
  return result.at("data");
}
Json job(LauncherService &service, const std::string &id) {
  const auto snapshot = service.snapshot();
  for (const auto &value : snapshot.at("jobs"))
    if (value.at("id") == id)
      return value;
  throw std::runtime_error("Job disappeared");
}
Json wait_for(LauncherService &service, const std::string &id,
              const std::function<bool(const Json &)> &done) {
  Json value;
  for (unsigned i = 0; i < 4000; ++i) {
    value = job(service, id);
    if (done(value))
      return value;
    std::this_thread::sleep_for(5ms);
  }
  throw std::runtime_error("Job timed out: " + value.dump());
}
Json finished(LauncherService &service, const std::string &id) {
  return wait_for(service, id, [](const Json &value) {
    const auto state = value.at("state").get<std::string>();
    return state == "completed" || state == "failed" || state == "cancelled" ||
           state == "interrupted";
  });
}
std::string last_job(const Json &snapshot) { return snapshot.at("jobs").back().at("id"); }
std::uintmax_t size_of(const fs::path &file) {
  std::error_code error;
  const auto size = fs::file_size(file, error);
  return error ? 0 : size;
}
bool stopped_growing(const fs::path &file) {
  std::this_thread::sleep_for(100ms);
  const auto first = size_of(file);
  std::this_thread::sleep_for(150ms);
  return first > 0 && size_of(file) == first;
}

void process_primitives(const fs::path &tool, const fs::path &root) {
  ProcessRequest request;
  request.executable = tool;
  request.arguments = {"--echo",     "two words",     "a \"quoted\" value",
                       "trailing\\", "",              "\xC3\xA9\xE6\xBC\xA2",
                       "%PATH%",     "a & echo nope", "semi;colon"};
  std::string output;
  request.output = [&](std::string_view bytes) { output.append(bytes); };
  check(run_process(request).exit_code == 0, "Echo fixture must run");
  std::string normalized;
  for (const char c : output)
    if (c != '\r')
      normalized += c;
  std::string expected;
  for (std::size_t i = 1; i < request.arguments.size(); ++i)
    expected += "[" + request.arguments[i] + "]\n";
  check(normalized == expected, "Arguments must reach the child byte for byte, without a shell");
  check(utf8_text("ok\xFFz") == "ok\xEF\xBF\xBDz", "Invalid output bytes must be replaced");
  request.executable = root / "does-not-exist";
  rejects([&] { run_process(request); }, "A missing program must be reported");
}

void tool_arguments(const fs::path &root) {
  const auto &inspector = developer_tool("module-inspector");
  const auto input = utf8(root / "in.xex");
  const auto built = build_tool_arguments(inspector, {{"input", input}, {"identity", true}});
  check(built.arguments == std::vector<std::string>({input, "--identity"}) && !built.writes,
        "Read-only arguments must follow the contract order");
  rejects([&] { build_tool_arguments(inspector, Json::object()); }, "Required input is enforced");
  rejects([&] { build_tool_arguments(inspector, {{"input", "relative.xex"}}); },
          "Relative paths are rejected");
  rejects([&] { build_tool_arguments(inspector, {{"input", input}, {"surprise", "x"}}); },
          "Unknown arguments are rejected");
  const auto writing = build_tool_arguments(
      developer_tool("recomp-driver"), {{"input", input}, {"output", utf8(root / "generated")}});
  check(writing.writes && writing.output_folder == root / "generated",
        "Writing tools need confirmation and expose their output folder");
}

struct Fixture {
  fs::path root, state, tools, cache, module, settings, tool, host;
  std::string game(LauncherService &service, const std::string &scenario) const {
    const auto file = root / (scenario + ".iso");
    std::ofstream(file) << scenario;
    require(service, "library.import", {{"paths", Json::array({utf8(file)})}});
    const auto id = service.snapshot().at("games").back().at("id").get<std::string>();
    require(service, "library.update", {{"id", id}, {"moduleId", "fixture.module"}});
    return id;
  }
};

void preparation(const Fixture &f) {
  std::string slow_job, slow_game;
  {
    LauncherService service(f.state, false, f.host);
    require(service, "modules.import", {{"path", utf8(f.module)}});
    const auto ok = f.game(service, "ok");
    rejects([&] { require(service, "game.prepare", {{"gameId", ok}}); },
            "A missing tool must be reported before queueing");
    service.configure_prepare_tool(f.tool);

    // Success, then launch with the path this job returned.
    const auto launched = request(service, "session.launch", {{"gameId", ok}});
    check(launched.at("ok"), "An unprepared game must queue preparation instead of failing");
    const auto id = launched.at("data").at("jobId").get<std::string>();
    auto done = finished(service, id);
    check(done.at("kind") == "game.prepare" && done.at("state") == "completed" &&
              done.at("outcome") == "prepared",
          "Preparation must complete");
    check(!done.contains("warning"), "The prepared game must launch");
    const auto record = read_document(f.state / "active-session.json");
    const auto config =
        read_document(fs::u8path(record.at("sessionDir").get<std::string>()) / "launch-config.json");
    check(config.at("nativeExtensionPath") == utf8(f.cache / "ok.dll"),
          "The launch must use the prepared extension");
    check(config.at("adaptiveObservationPath").get<std::string>().find(ok) != std::string::npos,
          "Runtime feedback must be requested for the prepared game");
    check(config.at("multiplayer").at("mode") == "offline", "Co-op defaults to offline");
    require(service, "session.stop");
    for (unsigned i = 0; i < 1000 && service.snapshot().at("session").at("state") != "stopped"; ++i)
      std::this_thread::sleep_for(5ms);

    // Cache hit: no second build.
    done = finished(service, last_job(require(service, "game.prepare", {{"gameId", ok}})));
    check(done.at("outcome") == "cacheHit", "A prepared game must not be rebuilt");

    for (const auto &[scenario, exit, code] :
         {std::tuple{"content", 2, "PREPARE_FAILED"}, std::tuple{"toolchain", 5,
                                                                 "TOOLCHAIN_NOT_FOUND"},
          std::tuple{"noresult", 0, "PREPARE_RESULT_MISSING"}}) {
      const auto game = f.game(service, scenario);
      done = finished(service, last_job(require(service, "game.prepare", {{"gameId", game}})));
      check(done.at("state") == "failed" && done.at("exitCode") == exit &&
                done.at("errorCode") == code && done.at("canRetry"),
            "Each preparation failure must keep its cause");
      if (std::string(scenario) == "content")
        check(done.at("error").get<std::string>().find("fixture disc is unreadable") !=
                  std::string::npos,
              "The tool's own error must be shown");
      if (std::string(scenario) == "toolchain")
        check(done.at("error").get<std::string>().find("compiler toolchain") != std::string::npos,
              "A missing toolchain needs a clear message");
    }

    // A tool that ignores the stop signal is killed once the grace period ends.
    const auto stubborn = f.game(service, "stubborn");
    const auto ignoring = last_job(require(service, "game.prepare", {{"gameId", stubborn}}));
    wait_for(service, ignoring, [](const Json &v) { return v.value("progress", 0) == 40; });
    require(service, "jobs.cancel", {{"id", ignoring}});
    check(wait_for(service, ignoring,
                   [](const Json &v) { return v.value("state", "") != "cancelling"; })
                  .at("state") == "cancelled",
          "A tool that ignores the stop signal must still be cancelled");

    slow_game = f.game(service, "slow");
    auto queued = last_job(require(service, "game.prepare", {{"gameId", slow_game}}));
    wait_for(service, queued, [](const Json &v) { return v.value("progress", 0) == 40; });
    rejects([&] { require(service, "game.prepare", {{"gameId", slow_game}}); },
            "One preparation per game");
    // The long preparation does not occupy the shared operation worker.
    done = finished(service, last_job(require(service, "modules.rescan")));
    check(done.at("state") == "completed", "Other operations run while a game is prepared");
    require(service, "jobs.cancel", {{"id", queued}});
    check(finished(service, queued).at("state") == "cancelled", "Preparation must cancel");

    slow_job = last_job(require(service, "game.prepare", {{"gameId", slow_game}}));
    wait_for(service, slow_job, [](const Json &v) { return v.value("progress", 0) == 40; });
  } // The launcher closes while the tool runs.
  LauncherService service(f.state, false, f.host);
  const auto interrupted = job(service, slow_job);
  check(interrupted.at("state") == "interrupted" && interrupted.at("canRetry"),
        "An interrupted preparation must be recoverable");
  service.configure_prepare_tool(f.tool);
  std::ofstream(f.root / "slow.iso") << "ok";
  const auto retried = last_job(require(service, "jobs.retry", {{"id", slow_job}}));
  check(finished(service, retried).at("state") == "completed", "Retry must prepare again");
}

void multiplayer(const Fixture &f) {
  LauncherService service(f.state, false, f.host);
  rejects([&] { require(service, "multiplayer.save", {{"mode", "xenonNetwork"}}); },
          "Xenon Network needs a configured service");
  rejects(
      [&] {
        require(service, "multiplayer.save",
                {{"mode", "systemLink"}, {"peers", Json::array({"999.1.1.1"})}});
      },
      "Malformed peers are rejected");
  Json peers = Json::array();
  for (int i = 0; i < 17; ++i)
    peers.push_back("10.0.0." + std::to_string(i));
  rejects(
      [&] {
        require(service, "multiplayer.save", {{"mode", "systemLink"}, {"peers", peers}});
      },
      "The peer list is bounded");
  require(service, "multiplayer.save",
          {{"mode", "systemLink"},
           {"peers", Json::array({"10.0.0.2", "friend.example"})},
           {"adapterAddress", "192.168.1.5"},
           {"displayName", "Pilot"},
           {"baseUrl", "https://service.example"},
           {"environment", "Production"}});
  const auto game = service.snapshot().at("games")[0].at("id").get<std::string>();
  require(service, "library.update", {{"id", game}, {"moduleId", ""}});
  const auto launch = request(service, "session.launch", {{"gameId", game}});
  if (!launch.at("ok"))
    throw std::runtime_error(launch.at("error").at("message").get<std::string>());
  const auto record = read_document(f.state / "active-session.json");
  const auto config =
      read_document(fs::u8path(record.at("sessionDir").get<std::string>()) / "launch-config.json");
  check(config.at("multiplayer") ==
            Json({{"mode", "systemLink"},
                  {"peers", Json::array({"10.0.0.2", "friend.example"})},
                  {"adapterAddress", "192.168.1.5"},
                  {"displayName", "Pilot"},
                  {"service",
                   {{"baseUrl", "https://service.example"}, {"environment", "Production"}}}}),
        "The launch configuration must carry exactly the co-op block");
  require(service, "session.stop");
}

void developer(const Fixture &f) {
  LauncherService service(f.state, false, f.host);
  const auto file = [&](const std::string &name, const std::string &scenario) {
    const auto path = f.root / fs::u8path(name);
    std::ofstream(path) << scenario;
    return utf8(path);
  };
  const auto input = file("\xC3\xA9 space & input.xex", "echo");
  const auto run = [&](const std::string &path) {
    return action(service, "developer.run", {{"tool", "ir-dump"}, {"values", {{"input", path}}}});
  };
  require(service, "settings.set", {{"key", "developer/modeEnabled"}, {"value", false}});
  check(!run(input).at("ok"), "Developer tools need developer mode");
  require(service, "settings.set", {{"key", "developer/modeEnabled"}, {"value", true}});
  require(service, "developer.configure", {{"toolsDirectory", utf8(f.tools)}});
  auto done = finished(service, last_job(run(input).at("data")));
  auto output = done.at("output").get<std::string>();
  check(done.at("state") == "completed" && done.at("exitCode") == 0 &&
            output.find("[" + input + "]") != std::string::npos &&
            output.find("diagnostic line") != std::string::npos,
        "Unicode arguments, stdout and stderr must be captured");
  check(done.at("commandLine").get<std::string>().find("ir-dump") != std::string::npos,
        "The command line must be available for copying");

  done = finished(service, last_job(run(file("fail.xex", "fail")).at("data")));
  check(done.at("state") == "failed" && done.at("exitCode") == 3, "Exit codes must be reported");

  done = finished(service, last_job(run(file("flood.xex", "flood")).at("data")));
  output = done.at("output").get<std::string>();
  check(output.size() <= 64 * 1024 && done.at("outputTruncated") == true &&
            output.find("end of flood") != std::string::npos,
        "Output in the snapshot is a bounded tail");

  const auto sleeper = file("sleep.xex", "sleep");
  const auto heartbeat = fs::u8path(sleeper + ".heartbeat");
  const auto id = last_job(run(sleeper).at("data"));
  for (unsigned i = 0; i < 1000 && size_of(heartbeat) == 0; ++i)
    std::this_thread::sleep_for(5ms);
  require(service, "jobs.cancel", {{"id", id}});
  check(finished(service, id).at("state") == "cancelled", "Tool runs must cancel");
  check(stopped_growing(heartbeat), "Cancel must end the whole process tree");

  check(!action(service, "developer.run",
                {{"tool", "recomp-driver"},
                 {"values", {{"input", input}, {"output", utf8(f.root / "out")}}}})
             .at("ok"),
        "Writing runs need confirmation");
}

int main(int argc, char **argv) {
  const auto root = fs::temp_directory_path() / ("xenon-process-jobs-" + make_id());
  int result = 0;
  try {
    check(argc == 4, "Supply settings schema, fixture tool and fixture host");
    Fixture f{root,
              root / "state",
              root / "tools",
              root / "state" / "prepared",
              root / "module",
              fs::u8path(argv[1]),
              fs::u8path(argv[2]),
              fs::u8path(argv[3])};
    fs::create_directories(f.state);
    fs::create_directories(f.tools);
    fs::create_directories(f.module / "xenon-analysis");
    fs::copy_file(f.settings, f.state / "settings-schema.json");
    fs::copy_file(f.tool, f.tools / executable_name("ir-dump"));
    write_document(f.module / "module.json",
                   {{"id", "fixture.module"}, {"name", "Fixture module"}, {"version", "1.0.0"}});
    write_document(f.module / "xenon-analysis/manifest.json", {{"fixture", true}});
    process_primitives(f.tool, root);
    tool_arguments(root);
    preparation(f);
    multiplayer(f);
    developer(f);
    std::cout << "Preparation, developer jobs and launch configuration passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    result = 1;
  }
  std::error_code ignored;
  fs::remove_all(root, ignored);
  return result;
}
