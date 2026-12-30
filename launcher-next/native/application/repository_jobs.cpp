// Module repository list: user management and migration of state written before it existed.
#include "launcher_service.hpp"
#include "core/module_repositories.hpp"
#include "core/multiplayer.hpp"
#include "core/releases.hpp"
#include <algorithm>
namespace xenon::launcher_next {
namespace fs = std::filesystem;
void LauncherService::migrate_repositories() {
  if (state_.contains("moduleRepositories"))
    return;
  const auto file = storage_ / "state.json";
  const auto backup = storage_ / "state.before-repositories-v1.json";
  if (fs::exists(file) && !fs::exists(backup))
    fs::copy_file(file, backup);
  state_["moduleRepositories"] = default_repositories();
  if (!state_.contains("multiplayer"))
    state_["multiplayer"] = default_multiplayer();
  // A repository digest was only ever recorded for downloads from the official registry.
  const auto record = [](Json &module) {
    if (module.contains("repositoryDigest") && !module.contains("repository"))
      module["repository"] = module_repository;
  };
  for (auto &module : state_["modules"]) {
    record(module);
    if (module.contains("previousVersions"))
      for (auto &previous : module["previousVersions"])
        record(previous);
  }
  state_["revision"] = state_["revision"].get<std::int64_t>() + 1;
  persist(state_);
}
void LauncherService::execute_repositories(Json &next, const std::string &command,
                                           const Json &data) {
  auto &repositories = next["moduleRepositories"];
  if (command == "repositories.add") {
    const auto added = parse_module_repository(data.at("url").get<std::string>());
    if (!data.value("acknowledgeNativeCode", false))
      throw std::runtime_error("Modules from third-party repositories are native code that runs "
                               "with your permissions. Confirm the warning to add one.");
    for (const auto &row : repositories)
      if (same_repository(row.at("repository").get<std::string>(), added.repository))
        throw std::runtime_error("That module repository is already listed");
    if (repositories.size() > maximum_user_repositories)
      throw std::runtime_error("At most 16 module repositories can be added");
    repositories.push_back({{"repository", added.repository},
                            {"branch", added.branch},
                            {"enabled", true},
                            {"official", false}});
    return;
  }
  const auto name = data.at("repository").get<std::string>();
  auto &row = find_repository(repositories, name);
  if (command == "repositories.enable") {
    row["enabled"] = data.at("enabled").get<bool>();
    return;
  }
  if (command != "repositories.remove")
    throw std::runtime_error("Unknown repository command");
  if (official_repository_name(name))
    throw std::runtime_error("The official module repository can be disabled but not removed");
  // Installed modules keep their recorded repository, so nothing else can take over their updates.
  repositories.erase(std::remove_if(repositories.begin(), repositories.end(),
                                    [&](const auto &value) {
                                      return same_repository(
                                          value.at("repository").template get<std::string>(), name);
                                    }),
                     repositories.end());
  auto &entries = next["catalog"]["entries"];
  entries.erase(std::remove_if(entries.begin(), entries.end(),
                               [&](const auto &entry) {
                                 return same_repository(
                                     entry.value("repository", std::string(module_repository)),
                                     name);
                               }),
                entries.end());
  if (next["catalog"].contains("repositories"))
    for (auto status = next["catalog"]["repositories"].begin();
         status != next["catalog"]["repositories"].end();)
      if (same_repository(status.key(), name))
        status = next["catalog"]["repositories"].erase(status);
      else
        ++status;
}
} // namespace xenon::launcher_next
