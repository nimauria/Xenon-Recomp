// Module repositories: validation, conflicts, provenance, isolation and state migration.
#include "application/launcher_service.hpp"
#include "core/module_repositories.hpp"
#include "core/releases.hpp"
#include "repository_fixture.hpp"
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
Json action(LauncherService &service, const std::string &name, Json data = Json::object()) {
  return service.request({{"id", "test"},
                          {"version", 1},
                          {"command", "launcher.action"},
                          {"payload", {{"action", name}, {"data", data}}}});
}
Json require(LauncherService &service, const std::string &name, Json data = Json::object()) {
  auto result = action(service, name, data);
  if (!result.at("ok"))
    throw std::runtime_error(name + ": " + result.at("error").at("message").get<std::string>());
  return result.at("data");
}
Json run(LauncherService &service, const std::string &name, Json data = Json::object()) {
  const auto id = require(service, name, data).at("jobs").back().at("id").get<std::string>();
  for (unsigned i = 0; i < 2000; ++i) {
    const auto snapshot = service.snapshot();
    for (const auto &job : snapshot.at("jobs"))
      if (job.at("id") == id) {
        const auto state = job.at("state").get<std::string>();
        if ((state == "completed" || state == "failed") && !job.value("cleaningUp", false))
          return job;
      }
    std::this_thread::sleep_for(5ms);
  }
  throw std::runtime_error("Repository job timed out: " + name);
}

void parsing() {
  auto parsed = parse_module_repository("Some-Owner/mods.repo_1");
  check(parsed.repository == "Some-Owner/mods.repo_1" && parsed.branch.empty(), "owner/name");
  parsed = parse_module_repository("https://github.com/owner/name@feature/co-op");
  check(parsed.repository == "owner/name" && parsed.branch == "feature/co-op", "URL and branch");
  for (const auto *bad :
       {"", "owner", "owner/name/extra", "-owner/name", "owner-/name", "own--er/name",
        "owner/..", "owner/na me", "https://gitlab.com/owner/name",
        "http://github.com/owner/name", "https://github.com.evil.example/owner/name",
        "https://user@github.com/owner/name", "owner/name@../main", "owner/name@a b",
        "owner/name?x=1", "owner/name#x", "owner/name@", "owner/name@-x"})
    rejects([&] { parse_module_repository(bad); }, bad);
  rejects([] { parse_module_repository(std::string(40, 'a') + "/name"); }, "Owner length");
  rejects([] { parse_module_repository("owner/" + std::string(101, 'a')); }, "Name length");
  check(repository_base("o/n", "") == "https://raw.githubusercontent.com/o/n/HEAD/" &&
            repository_base("o/n", "dev") == "https://raw.githubusercontent.com/o/n/dev/",
        "The host is fixed");
  check(official_repository_name("NIMAURIA/xenon-modules"), "GitHub names ignore case");
}

Json entry(const std::string &id, const std::string &owner, const std::string &name) {
  return {{"schema", "xenon.module-entry"},
          {"version", 2},
          {"id", id},
          {"name", "Module from " + owner},
          {"type", "game"},
          {"description", "Test-only catalogue entry"},
          {"publisher", {{"name", owner}, {"verified", true}}},
          {"repository", {{"provider", "github"}, {"owner", owner}, {"name", name}}},
          {"sourcePath", "games/fixture/" + id},
          {"platforms", Json::array({host_key()})}};
}

void publish(const fs::path &root, Json &mapping, const std::string &owner, const std::string &name,
             const std::string &branch, const std::vector<std::string> &ids) {
  const auto base = "https://raw.githubusercontent.com/" + owner + "/" + name + "/" + branch + "/";
  const auto folder = root / (owner + "-" + name);
  fs::create_directories(folder);
  Json paths = Json::array();
  for (const auto &id : ids) {
    const auto path = "games/fixture/" + id + "/entry.json";
    paths.push_back(path);
    write_document(folder / (id + ".json"), entry(id, owner, name));
    mapping[base + path] = {{"file", owner + "-" + name + "/" + id + ".json"}};
    const auto package = folder / id;
    fs::create_directories(package);
    repository_fixture(package, mapping, base + "games/fixture/" + id, id, "1.0.0");
    // repository_fixture names files relative to its folder; make them relative to the root.
    for (const auto *file : {"xenon-module.json", "example.txt", "module.dll"})
      mapping[base + "games/fixture/" + id + "/" + file] = {
          {"file", owner + "-" + name + "/" + id + "/" + file}};
    mapping[base + "games/fixture/" + id + "/package.json"] = {
        {"file", owner + "-" + name + "/" + id + "/repository-package.json"}};
  }
  write_document(folder / "catalog.json",
                 {{"schema", "xenon.module-catalog"}, {"version", 2}, {"modules", paths}});
  mapping[base + "catalog.json"] = {{"file", owner + "-" + name + "/catalog.json"}};
  write_document(root / "responses.json", mapping);
}

const Json &named(const Json &rows, const char *key, const std::string &value) {
  for (const auto &row : rows)
    if (row.at(key) == value)
      return row;
  throw std::runtime_error("Missing row " + value);
}

void service_flow(const fs::path &root, const fs::path &settings) {
  const auto state = root / "state";
  fs::create_directories(state);
  fs::copy_file(settings, state / "settings-schema.json");
  Json mapping = Json::object();
  publish(root, mapping, "nimauria", "Xenon-Modules", "main", {"shared.module"});
  publish(root, mapping, "someone", "mods", "dev", {"shared.module", "third.module"});
  auto http = fixture_http(root);
  {
    LauncherService service(state, false, {}, {}, http);
    check(service.snapshot().at("moduleRepositories").size() == 1,
          "The official repository is always listed");
    check(!action(service, "repositories.remove", {{"repository", "nimauria/Xenon-Modules"}})
               .at("ok"),
          "The official repository cannot be removed");
    check(!action(service, "repositories.add", {{"url", "someone/mods@dev"}}).at("ok"),
          "Native code must be acknowledged");
    require(service, "repositories.add",
            {{"url", "someone/mods@dev"}, {"acknowledgeNativeCode", true}});
    require(service, "repositories.add",
            {{"url", "broken/repo"}, {"acknowledgeNativeCode", true}});
    check(!action(service, "repositories.add",
                  {{"url", "Someone/Mods"}, {"acknowledgeNativeCode", true}})
               .at("ok"),
          "Duplicates are refused regardless of case");
    check(run(service, "catalog.refresh").at("state") == "completed",
          "One failing repository must not block the others");
    auto snapshot = service.snapshot();
    const auto &rows = snapshot.at("moduleRepositories");
    check(named(rows, "repository", "broken/repo").at("state") == "error" &&
              !named(rows, "repository", "broken/repo").at("lastError").get<std::string>().empty(),
          "The failing repository reports its error");
    check(named(rows, "repository", "someone/mods").at("state") == "ready",
          "Healthy repositories stay ready");
    const auto &entries = snapshot.at("catalog").at("entries");
    check(entries.size() == 2, "One entry per module identity");
    const auto &shared = named(entries, "id", "shared.module");
    check(shared.at("repository") == "nimauria/Xenon-Modules" && shared.at("official") == true &&
              shared.at("conflicts") == Json::array({"someone/mods"}),
          "The official repository wins and the conflict is shown");
    const auto &third = named(entries, "id", "third.module");
    check(third.at("official") == false && third.at("verified") == false,
          "A repository cannot verify itself");

    check(run(service, "modules.checkUpdate", {{"id", "third.module"}}).at("state") == "completed",
          "Third-party release check");
    check(run(service, "modules.downloadUpdate", {{"id", "third.module"}}).at("state") ==
              "completed",
          "Third-party download");
    check(!action(service, "modules.installDownloaded", {{"id", "third.module"}}).at("ok"),
          "Third-party installation needs the warning confirmed");
    check(run(service, "modules.installDownloaded",
              {{"id", "third.module"}, {"acknowledgeNativeCode", true}})
              .at("state") == "completed",
          "Third-party installation");
    check(service.snapshot().at("modules")[0].at("repository") == "someone/mods",
          "Installations record where they came from");

    // The official repository starts publishing the same identity afterwards.
    publish(root, mapping, "nimauria", "Xenon-Modules", "main",
            {"shared.module", "third.module"});
    run(service, "catalog.refresh");
    snapshot = service.snapshot();
    check(named(snapshot.at("catalog").at("entries"), "id", "third.module").at("repository") ==
              "someone/mods",
          "An installed module only updates from its own repository");
    require(service, "repositories.enable",
            {{"repository", "someone/mods"}, {"enabled", false}});
    snapshot = service.snapshot();
    check(named(snapshot.at("catalog").at("entries"), "id", "third.module").at("updatesBlocked") ==
              true,
          "Disabling the source blocks updates instead of switching publisher");
    check(!action(service, "modules.checkUpdate", {{"id", "third.module"}}).at("ok"),
          "No update check against another publisher");
    require(service, "repositories.remove", {{"repository", "someone/mods"}});
    check(service.snapshot().at("modules").size() == 1,
          "Removing a repository keeps installed modules");
  }

  // State written before repositories existed.
  auto saved = read_document(state / "state.json");
  saved.erase("moduleRepositories");
  saved.erase("multiplayer");
  saved["modules"][0].erase("repository");
  saved["modules"][0]["repositoryDigest"] = std::string(64, 'a');
  write_document(state / "state.json", saved);
  LauncherService service(state, false, {}, {}, http);
  const auto snapshot = service.snapshot();
  check(snapshot.at("moduleRepositories").size() == 1 &&
            snapshot.at("modules")[0].at("repository") == "nimauria/Xenon-Modules" &&
            snapshot.at("multiplayer").at("mode") == "offline",
        "Old state migrates to the official repository");
  const auto backup = read_document(state / "state.before-repositories-v1.json");
  check(backup.at("modules")[0].at("id") == "third.module" &&
            !backup.contains("moduleRepositories"),
        "Migration keeps a copy of the previous state");
}

void claims() {
  auto source = entry("third.module", "someone", "mods");
  const auto path = "games/fixture/third.module/entry.json";
  (void)catalog_entry(source, path, host_key(), "someone/mods", "main");
  source["official"] = true;
  rejects([&] { (void)catalog_entry(source, path, host_key(), "someone/mods", "main"); },
          "A third-party entry must not claim to be official");
  auto spoofed = entry("third.module", "nimauria", "Xenon-Modules");
  rejects([&] { (void)catalog_entry(spoofed, path, host_key(), "someone/mods", "main"); },
          "An entry cannot name the official repository");
}

int main(int argc, char **argv) {
  const auto root = fs::temp_directory_path() / ("xenon-repositories-" + make_id());
  int result = 0;
  try {
    check(argc == 2, "Supply the settings schema fixture");
    fs::create_directories(root);
    parsing();
    claims();
    service_flow(root, fs::u8path(argv[1]));
    std::cout << "Repository validation, conflicts, provenance, isolation and migration passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    result = 1;
  }
  std::error_code ignored;
  fs::remove_all(root, ignored);
  return result;
}
