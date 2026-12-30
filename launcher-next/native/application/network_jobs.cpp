#include "launcher_service.hpp"
#include "platform/file_path.hpp"
#include "core/archive.hpp"
#include "core/releases.hpp"
#include "core/module_repositories.hpp"
#include "core/module_presentation.hpp"
#include "core/launcher_update.hpp"
#include "core/cache_storage.hpp"
#include "core/file_transfer.hpp"
#include "picosha2/picosha2.h"
#include <algorithm>
#include <array>
#include <map>
#include <chrono>
#include <fstream>
#include <set>
namespace xenon::launcher_next {
namespace fs = std::filesystem;
namespace {
std::string entry_base(const Json &entry) {
  return repository_base(entry.value("repository", std::string(module_repository)),
                         entry.value("branch", std::string("main")));
}
std::string now() {
  return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count());
}
bool active(const Json &job) {
  const auto state = job.value("state", "");
  return state == "queued" || state == "running" || state == "cancelling" || state == "committing";
}
Json &row(Json &rows, const std::string &id) {
  for (auto &entry : rows)
    if (entry.value("id", "") == id)
      return entry;
  throw std::runtime_error("Catalogue entry or operation no longer exists");
}
Json &update(Json &state, const std::string &id) {
  auto &value = id == "launcher" ? state["launcherUpdate"] : state["moduleUpdates"][id];
  if (!value.is_object())
    value = Json::object();
  return value;
}
std::string installed_version(const Json &state, const std::string &id) {
  if (id == "launcher")
    return launcher_version;
  for (const auto &module : state.at("modules"))
    if (module.at("id") == id)
      return module.value("version", "");
  return {};
}
bool package_changed(const Json &state, const std::string &id, const Json &package) {
  if (!package.is_object())
    return false;
  if (package.value("source", "") != "repository")
    return newer_version(package.value("version", ""), installed_version(state, id));
  for (const auto &module : state.at("modules"))
    if (module.at("id") == id)
      return module.value("repositoryDigest", "") !=
             package.at("asset").at("sha256").get<std::string>();
  return true;
}
void history(Json &next, const std::string &module, const std::string &action,
             const std::string &outcome, const std::string &message,
             const std::string &repository = "") {
  next["updateHistory"].push_back({{"id", make_id()},
                                   {"moduleId", module},
                                   {"repository", repository},
                                   {"action", action},
                                   {"outcome", outcome},
                                   {"message", message},
                                   {"time", now()}});
  while (next["updateHistory"].size() > 200)
    next["updateHistory"].erase(next["updateHistory"].begin());
}
Json download_owner(const std::string &id) {
  return {{"owner", "xenon-launcher-next-download"}, {"jobId", id}};
}
} // namespace
bool network_job_kind(const std::string &kind) {
  return kind == "catalog.refresh" || kind == "module.check" || kind == "module.checkAll" ||
         kind == "module.download" || kind == "launcher.check" || kind == "launcher.download";
}
void LauncherService::load_online_state() {
  if (!state_.contains("catalog")) {
    state_["catalog"] = {
        {"state", "idle"}, {"entries", Json::array()}, {"lastError", ""}, {"lastChecked", ""}};
    if (fs::is_regular_file(io_path(storage_ / "module-catalog-fallback.json")))
      try {
        const auto bundled = read_document(storage_ / "module-catalog-fallback.json");
        state_["catalog"]["entries"].push_back(
            catalog_entry(bundled, bundled.value("version", 1) == 2
                                       ? bundled.at("sourcePath").get<std::string>() + "/entry.json"
                                       : "modules/org.nimauria.project-gracemeria.json"));
        state_["catalog"]["state"] = "bundled";
      } catch (const std::exception &error) {
        state_["catalog"]["lastError"] = error.what();
      }
  }
  if (!state_.contains("moduleUpdates"))
    state_["moduleUpdates"] = Json::object();
  migrate_repositories();
  // Migrate persisted v1 entries as well as the bundled/offline catalogue.
  for (auto &entry : state_["catalog"]["entries"]) {
    // Entries saved before repositories were recorded all came from the official registry.
    if (entry.contains("branch"))
      centralize_module_entry(entry, entry.at("repository"), entry.at("branch"));
    else
      centralize_module_entry(entry);
    auto &value = state_["moduleUpdates"][entry.at("id").get<std::string>()];
    if (value.is_object() && value.contains("release") && value["release"].is_object() &&
        value["release"].value("source", "") != "repository")
      value = {{"state", "idle"}};
  }
  if (!state_.contains("launcherUpdate"))
    state_["launcherUpdate"] = {{"state", "idle"}, {"currentVersion", launcher_version}};
  if (!state_.contains("updateHistory"))
    state_["updateHistory"] = Json::array();
  auto &launcher = state_["launcherUpdate"];
  launcher["currentVersion"] = launcher_version;
  if (launcher.value("state", "") == "preparing" || launcher.value("state", "") == "restarting") {
    if (launcher.value("downloadVersion", "") == launcher_version) {
      launcher["state"] = "up-to-date";
      launcher["lastError"] = "";
    } else {
      launcher["state"] = "error";
      launcher["lastError"] =
          "The previous launcher update did not finish. The current installation was kept.";
      if (launcher.contains("_installPlan"))
        try {
          const auto status =
              launcher_update_status(fs::u8path(launcher.at("_installPlan").get<std::string>()));
          if (status.contains("error"))
            launcher["lastError"] = status.at("error");
        } catch (...) {
        }
    }
  }
}
void LauncherService::project_online(Json &result) const {
  const auto project_update = [&](Json &value, const std::string &id) {
    const auto installed = installed_version(state_, id);
    value["installedVersion"] = installed;
    const auto source = id == "launcher" ? nullptr : module_source_entry(state_, id);
    // A release checked against another repository says nothing about this one.
    if (source && value.contains("release") &&
        !same_repository(value.value("repository", std::string(module_repository)),
                         source->value("repository", std::string(module_repository)))) {
      for (const auto *key : {"release", "_packagePath", "downloadVersion", "downloadDigest"})
        value.erase(key);
      value["state"] = "idle";
    }
    if (id != "launcher" && !source) {
      for (const auto *key : {"release", "_packagePath", "downloadVersion", "downloadDigest"})
        value.erase(key);
      value["state"] = "idle";
    }
    const auto release = value.value("release", Json());
    const bool asset =
        release.is_object() && release.contains("asset") && release["asset"].is_object();
    const bool newer = package_changed(state_, id, release);
    const bool busy =
        std::any_of(state_["jobs"].begin(), state_["jobs"].end(), [&](const auto &job) {
          return active(job) && ((job.value("moduleId", "") == id) ||
                                 (job.value("kind", "") == "module.checkAll" && id != "launcher"));
        });
    const bool known = id == "launcher" || (source && !source->value("assetName", "").empty());
    value["canCheck"] = http_ && known && !busy && !update_preparing_;
    value["busy"] = busy || (id == "launcher" && update_preparing_);
    value["canDownload"] = http_ && asset && newer &&
                           !release["asset"].value("sha256", "").empty() && !busy &&
                           !update_preparing_;
    const bool staged = asset && !value.value("_packagePath", "").empty() &&
                        value.value("downloadVersion", "") == release.value("version", "") &&
                        value.value("downloadDigest", "") == release["asset"].value("sha256", "");
    value["canInstall"] = (id != "launcher" || !update_installation_.empty()) &&
                          !update_preparing_ && newer && !busy && staged;
    value["updateAvailable"] = !installed.empty() && newer;
    if (!busy && (value.value("state", "") == "ready-to-install" ||
                  value.value("state", "") == "up-to-date")) {
      if (release.is_object() && !newer)
        value["state"] = "up-to-date";
      else if (newer)
        value["state"] = staged ? "ready-to-install" : "update-available";
    }
    for (auto field = value.begin(); field != value.end();)
      if (!field.key().empty() && field.key()[0] == '_')
        field = value.erase(field);
      else
        ++field;
    if (value.contains("release") && value["release"].is_object())
      value["release"].erase("_files");
  };
  result["catalog"]["entries"] = effective_catalog_entries(state_);
  auto repositories = state_.at("moduleRepositories");
  const auto statuses = state_["catalog"].value("repositories", Json::object());
  for (auto &row : repositories) {
    const auto status = statuses.value(row.at("repository").get<std::string>(), Json::object());
    row["state"] = !row.value("enabled", true) ? "disabled" : status.value("state", "idle");
    row["lastError"] = status.value("lastError", "");
    row["lastChecked"] = status.value("lastChecked", "");
    row["entries"] = status.value("entries", 0);
  }
  result["moduleRepositories"] = std::move(repositories);
  result["catalog"].erase("repositories");
  for (auto &entry : result["catalog"]["entries"]) {
    const auto id = entry.at("id").get<std::string>();
    if (!result["moduleUpdates"].contains(id))
      result["moduleUpdates"][id] = {{"state", "idle"}};
    for (const auto *kind : {"tile", "hero"}) {
      auto &metadata = entry["launcher"];
      const auto file_key = "_" + std::string(kind) + "File",
                 version_key = "_" + std::string(kind) + "Version";
      if (metadata.contains(file_key))
        metadata[std::string(kind) + "Art"] = "xenon://app/catalog-" + std::string(kind) + "/" +
                                              id + "?v=" + metadata.value(version_key, "");
      else
        metadata.erase(std::string(kind) + "Art");
      metadata.erase(file_key);
      metadata.erase(version_key);
    }
  }
  for (auto value = result["moduleUpdates"].begin(); value != result["moduleUpdates"].end();
       ++value)
    project_update(value.value(), value.key());
  project_update(result["launcherUpdate"], "launcher");
}
void LauncherService::enqueue_network(Json &next, const std::string &kind,
                                      const std::string &module_id) {
  if (!http_)
    throw std::runtime_error("Online services are disabled in this launcher session");
  if (!network_job_kind(kind))
    throw std::runtime_error("Unsupported online operation");
  if (kind == "module.download")
    for (const auto &job : next["jobs"])
      if (active(job) && job.value("_command", "") == "modules.uninstall")
        throw std::runtime_error("Wait for module uninstall before downloading packages");
  unsigned pending = 0;
  for (const auto &job : next["jobs"])
    if (active(job)) {
      if (cache_relocation_job(job))
        throw std::runtime_error(
            "Wait for cache relocation to finish before starting online operations");
      ++pending;
      if (job.value("kind", "") == kind && job.value("moduleId", "") == module_id)
        throw std::runtime_error("This online operation is already active");
    }
  if (pending >= 32)
    throw std::runtime_error("The operation queue is full");
  while (next["jobs"].size() >= 100) {
    auto &jobs = next["jobs"];
    const auto old = std::find_if(jobs.begin(), jobs.end(), [](const auto &job) {
      return !active(job) && !job.value("_cleanup", false);
    });
    if (old == jobs.end())
      break;
    jobs.erase(old);
  }
  Json job = {{"id", make_id()},    {"kind", kind},  {"moduleId", module_id}, {"state", "queued"},
              {"phase", "Waiting"}, {"progress", 0}, {"createdAt", now()}};
  if (kind == "catalog.refresh") {
    job["title"] = "Refresh module catalogue";
    next["catalog"]["state"] = "loading";
    next["catalog"]["lastError"] = "";
  } else if (kind == "module.checkAll") {
    job["title"] = "Check module updates";
    job["_entries"] = Json::array();
    for (const auto &module : next["modules"]) {
      const auto source = module_source_entry(next, module.at("id"));
      if (source && !source->value("assetName", "").empty())
        job["_entries"].push_back(*source);
    }
  } else {
    const bool launcher = kind.rfind("launcher.", 0) == 0;
    const auto id = launcher ? "launcher" : module_id;
    Json entry = launcher ? Json{{"id", "launcher"},
                                 {"name", "Xenon Launcher"},
                                 {"repository", "nimauria/Xenon-Recomp"},
                                 {"assetName", "xenon-launcher-next-" + host_key() + ".zip"}}
                          : Json();
    if (!launcher) {
      const auto source = module_source_entry(next, id);
      if (!source)
        throw std::runtime_error("This module's repository is disabled, removed or no longer "
                                 "lists it; it only updates from the repository it came from");
      entry = *source;
    }
    if (entry.value("assetName", "").empty())
      throw std::runtime_error("This module has no package for " + host_key());
    job["moduleId"] = id;
    job["_entry"] = entry;
    auto &value = update(next, id);
    value["lastError"] = "";
    if (kind == "module.check" || kind == "launcher.check") {
      job["title"] = "Check " + entry.at("name").get<std::string>();
      value["state"] = "checking";
      job["_prerelease"] = next["settings"].value(
          launcher ? "updates/prerelease" : "updates/modulePrerelease", false);
    } else {
      if (!launcher && !same_repository(value.value("repository", std::string(module_repository)),
                                        entry.value("repository", std::string(module_repository))))
        throw std::runtime_error("Check this module's repository again before downloading");
      if (!value.contains("release") || !value["release"].is_object() ||
          value["release"]["asset"].is_null() ||
          value["release"]["asset"].value("sha256", "").empty())
        throw std::runtime_error(launcher
            ? "Check for a release with a SHA-256 package digest before downloading"
            : "Check and verify the module repository files before downloading");
      job["title"] = "Download " + entry.at("name").get<std::string>() + " " +
                     value["release"].at("version").get<std::string>();
      job["_release"] = value.at("release");
      job["_cacheLocation"] = cache_location(storage_, next);
      value["state"] = "downloading";
    }
    value["jobId"] = job["id"];
  }
  next["jobs"].push_back(job);
}
Json LauncherService::fetch_json(const std::string &url,
                                 const std::shared_ptr<std::atomic_bool> &cancel) {
  std::string body;
  const auto response = http_->get(url, {8 * 1024 * 1024,
                                         "",
                                         [&] { return cancel->load(); },
                                         [&](std::string_view bytes) { body.append(bytes); },
                                         {}});
  if (response.status == 403 || response.status == 429)
    throw std::runtime_error(
        "GitHub is limiting requests. Cached information is retained; try again later.");
  if (response.status < 200 || response.status >= 300)
    throw std::runtime_error("The update service returned HTTP " + std::to_string(response.status));
  return Json::parse(body);
}
void LauncherService::complete_job(const std::string &id,
                                   const std::function<void(Json &)> &mutation, bool finish) {
  std::lock_guard lock(mutex_);
  auto next = state_;
  if (row(next["jobs"], id).value("state", "") == "cancelling")
    throw OperationCancelled();
  mutation(next);
  auto &job = row(next["jobs"], id);
  if (finish) {
    job["state"] = "completed";
    job["phase"] = "Completed";
    job["progress"] = 100;
    job["endedAt"] = now();
  }
  next["revision"] = state_["revision"].get<std::int64_t>() + 1;
  persist(next);
  state_ = std::move(next);
}
void LauncherService::apply_online_error(Json &next, const Json &job, const std::string &message) {
  if (!network_job_kind(job.value("kind", "")))
    return;
  const auto id = job.value("moduleId", "");
  if (job.at("kind") == "catalog.refresh") {
    next["catalog"]["state"] = "offline";
    next["catalog"]["lastError"] = message;
  } else if (!id.empty()) {
    auto &value = update(next, id);
    value["state"] = "error";
    value["lastError"] = message;
    history(next, id, job.at("kind"), "failure", message);
  }
}
void LauncherService::fail_network(const Json &job, const std::string &message) {
  std::lock_guard lock(mutex_);
  auto next = state_;
  apply_online_error(next, job, message);
  next["revision"] = state_["revision"].get<std::int64_t>() + 1;
  persist(next);
  state_ = std::move(next);
}
void LauncherService::cleanup_download(const Json &job) {
  const auto id = job.at("id").get<std::string>();
  if (id.empty() || id.size() > 100 ||
      id.find_first_not_of("0123456789abcdef-") != std::string::npos)
    throw std::runtime_error("Invalid download identity");
  const auto location = job.value("_cacheLocation", cache_location(storage_, Json::object()));
  const auto directory = cache_root(storage_, location) / "downloads" / id;
  if (!fs::exists(io_path(directory)))
    return;
  check_cache_location(storage_, location);
  if (normal_path(fs::weakly_canonical(io_path(directory))) != directory ||
      read_document(directory / "owner.json", 4096) != download_owner(id))
    throw std::runtime_error("Download ownership changed; temporary files were retained");
  {
    std::lock_guard lock(mutex_);
    for (const auto &value : state_["moduleUpdates"])
      if (value.value("_downloadId", "") == id)
        return;
    if (state_["launcherUpdate"].value("_downloadId", "") == id)
      return;
  }
  check_transfer_tree(directory);
  fs::remove_all(io_path(directory));
}
void LauncherService::run_network(const Json &job,
                                  const std::shared_ptr<std::atomic_bool> &cancel) {
  const auto kind = job.at("kind").get<std::string>(), id = job.at("id").get<std::string>();
  const auto cancelled = [&] {
    if (cancel->load())
      throw OperationCancelled();
  };
  cancelled();
  if (kind == "catalog.refresh") {
    update_job(id, {{"phase", "Loading module registry"}, {"progress", 5}});
    Json repositories, previous;
    {
      std::lock_guard lock(mutex_);
      repositories = state_.at("moduleRepositories");
      previous = state_.at("catalog").at("entries");
    }
    Json enabled = Json::array();
    for (const auto &repository : repositories)
      if (repository.value("enabled", true))
        enabled.push_back(repository);
    Json entries = Json::array(), errors = Json::array(), statuses = Json::object();
    std::size_t size = 0, failed = 0;
    std::string first_failure;
    // Each repository succeeds or fails alone; a failed one keeps its cached listing.
    for (std::size_t r = 0; r < enabled.size(); ++r) {
      cancelled();
      const auto name = enabled[r].at("repository").get<std::string>();
      const auto branch = enabled[r].value("branch", std::string());
      const bool official = official_repository_name(name);
      const auto prefix = official ? std::string() : name + " ";
      const std::size_t budget = official ? 8 * 1024 * 1024 : 1024 * 1024;
      Json loaded = Json::array();
      std::size_t used = 0;
      try {
        const auto base = repository_base(name, branch);
        const auto paths = catalog_paths(fetch_json(base + "catalog.json", cancel));
        std::set<std::string> seen;
        unsigned rejected = 0;
        for (std::size_t i = 0; i < paths.size(); ++i) {
          cancelled();
          const auto path = paths[i].get<std::string>();
          try {
            auto entry =
                catalog_entry(fetch_json(base + path, cancel), path, host_key(), name, branch);
            if (!seen.insert(entry.at("id").get<std::string>()).second)
              throw std::runtime_error("Duplicate module identity");
            cache_catalog_art(entry, cancel);
            used += entry.dump().size();
            if (used > budget || size + used > 8 * 1024 * 1024)
              throw std::runtime_error("Module catalogue metadata exceeds its size limit");
            loaded.push_back(std::move(entry));
          } catch (const OperationCancelled &) {
            throw;
          } catch (const std::exception &error) {
            ++rejected;
            errors.push_back(prefix + path + ": " + error.what());
          }
          update_job(id, {{"phase", "Loading module entries"},
                          {"progress",
                           5 + static_cast<int>(90 * (r * paths.size() + i + 1) /
                                                std::max<std::size_t>(
                                                    1, enabled.size() * paths.size()))}});
        }
        if (!paths.empty() && loaded.empty())
          throw std::runtime_error(
              "No module registry entries could be loaded. The cached catalogue was preserved.");
        size += used;
        statuses[name] = {{"state", rejected ? "partial" : "ready"},
                          {"lastError", rejected ? "Some module entries could not be loaded" : ""},
                          {"lastChecked", now()},
                          {"entries", loaded.size()}};
      } catch (const OperationCancelled &) {
        throw;
      } catch (const std::exception &error) {
        ++failed;
        if (first_failure.empty())
          first_failure = error.what();
        errors.push_back(name + ": " + error.what());
        loaded = Json::array();
        for (const auto &entry : previous)
          if (same_repository(entry.value("repository", std::string(module_repository)), name))
            loaded.push_back(entry);
        statuses[name] = {{"state", "error"},
                          {"lastError", error.what()},
                          {"lastChecked", now()},
                          {"entries", loaded.size()}};
      }
      for (auto &entry : loaded)
        entries.push_back(std::move(entry));
    }
    if (failed && failed == enabled.size()) {
      std::lock_guard lock(mutex_);
      auto next = state_;
      next["catalog"]["repositories"] = statuses;
      next["revision"] = state_["revision"].get<std::int64_t>() + 1;
      persist(next);
      state_ = std::move(next);
      throw std::runtime_error(first_failure);
    }
    complete_job(id, [&](Json &next) {
      // Repositories removed while this refresh ran do not come back.
      Json kept = Json::array(), status = Json::object();
      for (const auto &repository : next["moduleRepositories"]) {
        const auto name = repository.at("repository").get<std::string>();
        for (const auto &entry : entries)
          if (same_repository(entry.value("repository", std::string(module_repository)), name))
            kept.push_back(entry);
        if (statuses.contains(name))
          status[name] = statuses.at(name);
      }
      next["catalog"] = {
          {"state", errors.empty() ? "ready" : "partial"},
          {"entries", kept},
          {"errors", errors},
          {"repositories", status},
          {"lastChecked", now()},
          {"lastError", errors.empty() ? "" : "Some module entries could not be loaded"}};
      refresh_module_presentations(next);
      for (const auto &operation : next["jobs"])
        if (operation.at("id") == id && operation.contains("_metadataRefresh"))
          for (auto request = operation.at("_metadataRefresh").begin();
               request != operation.at("_metadataRefresh").end(); ++request)
            for (auto &game : next["games"])
              if (game.at("id") == request.key() &&
                  game.value("moduleId", "") == request.value().at("moduleId").get<std::string>() &&
                  game.at("title") == request.value().at("expectedTitle"))
                for (const auto &module : next["modules"])
                  if (module.at("id") == request.value().at("moduleId"))
                    apply_module_presentation(
                        game, module,
                        presentation_catalog_entry(next, module.at("id").get<std::string>()),
                        next["revision"].get<std::int64_t>() + 1, true);
      if (job.value("_checkInstalled", false))
        enqueue_network(next, "module.checkAll");
    });
    return;
  }
  const auto check_release = [&](const Json &entry, bool prerelease) {
    const auto module_id = entry.at("id").get<std::string>();
    Json release = nullptr;
    if (module_id == "launcher") {
      release = best_release(fetch_json("https://api.github.com/repos/" +
                                            entry.at("repository").get<std::string>() +
                                            "/releases?per_page=30",
                                        cancel),
                             entry.at("repository"), entry.at("assetName"), prerelease);
    } else {
      release = repository_package(
          fetch_json(entry_base(entry) + entry.at("sourcePath").get<std::string>() +
                         "/package.json",
                     cancel),
          entry);
    }
    cancelled();
    std::lock_guard lock(mutex_);
    auto next = state_;
    auto &value = update(next, module_id);
    const auto current = installed_version(next, module_id);
    value["release"] = release;
    if (module_id != "launcher")
      value["repository"] = entry.value("repository", std::string(module_repository));
    value["installedVersion"] = current;
    value["lastChecked"] = now();
    value["lastError"] = "";
    if (release.is_null())
      value["state"] = "no-release";
    else if (release["asset"].is_null())
      value["state"] = "package-unavailable";
    else if (release["asset"].value("sha256", "").empty())
      value["state"] = "digest-unavailable";
    else if (!package_changed(next, module_id, release))
      value["state"] = "up-to-date";
    else
      value["state"] = current.empty() ? "available" : "update-available";
    history(next, module_id, "check", "success", value.at("state"),
            entry.value("repository", ""));
    next["revision"] = state_["revision"].get<std::int64_t>() + 1;
    persist(next);
    state_ = std::move(next);
  };
  if (kind == "module.check" || kind == "launcher.check") {
    update_job(id, {{"phase", kind == "launcher.check" ? "Checking GitHub releases"
                                                       : "Checking module repository"},
                    {"progress", 10}});
    check_release(job.at("_entry"), job.value("_prerelease", false));
    complete_job(id, [](Json &) {});
    return;
  }
  if (kind == "module.checkAll") {
    const auto &entries = job.at("_entries");
    for (std::size_t i = 0; i < entries.size(); ++i) {
      cancelled();
      update_job(id, {{"phase", "Checking " + entries[i].at("name").get<std::string>()},
                      {"progress", static_cast<int>(100 * i / entries.size())}});
      bool prerelease = false;
      {
        std::lock_guard lock(mutex_);
        prerelease = state_["settings"].value("updates/modulePrerelease", false);
      }
      try {
        check_release(entries[i], prerelease);
      } catch (const OperationCancelled &) {
        throw;
      } catch (const std::exception &error) {
        auto failed = job;
        failed["moduleId"] = entries[i].at("id");
        fail_network(failed, error.what());
      }
    }
    complete_job(id, [](Json &) {});
    return;
  }
  if (kind == "module.download" || kind == "launcher.download") {
    const auto &release = job.at("_release");
    const auto &asset = release.at("asset");
    const auto expected = sha256_digest(asset.at("sha256"));
    if (expected.empty())
      throw std::runtime_error("Missing SHA-256 package digest");
    const auto location = job.value("_cacheLocation", cache_location(storage_, Json::object()));
    check_cache_location(storage_, location, true);
    const auto directory = cache_root(storage_, location) / "downloads" / id;
    fs::create_directories(io_path(directory.parent_path()));
    if (redirected_path(directory.parent_path()) ||
        normal_path(fs::weakly_canonical(io_path(directory.parent_path()))) !=
            directory.parent_path())
      throw std::runtime_error("Download cache was redirected");
    if (!fs::create_directory(io_path(directory)) ||
        normal_path(fs::weakly_canonical(io_path(directory))) != directory)
      throw std::runtime_error("Could not create a fresh download directory");
    write_document(directory / "owner.json", download_owner(id));
    const auto partial = directory / "package.part", complete = directory / "package.zip";
    picosha2::hash256_one_by_one hash;
    auto last = std::chrono::steady_clock::time_point{};
    update_job(id, {{"phase", "Downloading package"}, {"progress", 1}});
    HttpResponse response;
    std::string archive_digest = expected;
    if (kind == "module.download") {
      std::map<std::string, std::string> files;
      std::uint64_t done = 0;
      for (const auto &file : release.at("_files")) {
        cancelled();
        const auto path = file.at("path").get<std::string>();
        std::string bytes;
        const auto size = file.at("size").get<std::uint64_t>();
        const auto result =
            http_->get(entry_base(job.at("_entry")) +
                           job.at("_entry").at("sourcePath").get<std::string>() + "/" + path,
                       {size,
                        "",
                        [&] { return cancel->load(); },
                        [&](std::string_view chunk) {
                          if (chunk.size() > size - bytes.size())
                            throw std::runtime_error("Repository file exceeds its declared size");
                          bytes.append(chunk);
                        },
                        {}});
        if (result.status < 200 || result.status >= 300 || bytes.size() != size ||
            picosha2::hash256_hex_string(bytes.begin(), bytes.end()) !=
                file.at("sha256").get<std::string>())
          throw std::runtime_error(
              "Repository file failed SHA-256 verification; check for updates and retry");
        done += size;
        files.emplace(path, std::move(bytes));
        update_job(id,
                   {{"phase", "Downloading module files"},
                    {"progress", static_cast<int>(95 * done /
                                                  std::max<std::uint64_t>(
                                                      1, asset.at("size").get<std::uint64_t>()))},
                    {"bytesDone", done},
                    {"bytesTotal", asset.at("size")}});
      }
      cancelled();
      write_zip(partial, files);
      std::ifstream archive(io_path(partial), std::ios::binary);
      std::array<char, 65536> buffer{};
      while (archive) {
        cancelled();
        archive.read(buffer.data(), buffer.size());
        hash.process(buffer.begin(), buffer.begin() + archive.gcount());
      }
      if (!archive.eof())
        throw std::runtime_error("Could not verify staged module archive");
      hash.finish();
      archive_digest = picosha2::get_hash_hex_string(hash);
    } else {
      {
        std::ofstream output(io_path(partial), std::ios::binary);
        if (!output)
          throw std::runtime_error("Could not create a download file");
        response = http_->get(
            asset.at("url"),
            {512ull * 1024 * 1024, "", [&] { return cancel->load(); },
             [&](std::string_view bytes) {
               output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
               if (!output)
                 throw std::runtime_error("Could not write the downloaded package");
               hash.process(bytes.begin(), bytes.end());
             },
             [&](std::uint64_t done, std::uint64_t total) {
               const auto current = std::chrono::steady_clock::now();
               if (current - last < std::chrono::milliseconds(200))
                 return;
               const auto size = total ? total : asset.at("size").get<std::uint64_t>();
               update_job(id, {{"phase", "Downloading package"},
                               {"progress", static_cast<int>(std::min<std::uint64_t>(
                                                95, 95 * done / std::max<std::uint64_t>(1, size)))},
                               {"bytesDone", done},
                               {"bytesTotal", size}});
               last = current;
             }});
        output.flush();
        if (!output)
          throw std::runtime_error("Could not flush the downloaded package");
      }
      cancelled();
      if (response.status < 200 || response.status >= 300)
        throw std::runtime_error("Package download returned HTTP " +
                                 std::to_string(response.status));
      if (response.bytes != asset.at("size").get<std::uint64_t>())
        throw std::runtime_error("The package size does not match its release metadata");
      hash.finish();
      if (picosha2::get_hash_hex_string(hash) != expected)
        throw std::runtime_error("The downloaded package failed SHA-256 verification");
    }
    fs::rename(io_path(partial), io_path(complete));
    const auto module_id = job.at("moduleId").get<std::string>();
    complete_job(id, [&](Json &next) {
      auto &value = update(next, module_id);
      value["state"] = "ready-to-install";
      value["_packagePath"] = path_string(complete);
      value["_downloadId"] = id;
      value["_cacheLocation"] = location;
      value["downloadVersion"] = release.at("version");
      value["downloadDigest"] = expected;
      value["_archiveDigest"] = archive_digest;
      value["lastError"] = "";
      history(next, module_id, "download", "success", "Package downloaded and SHA-256 verified",
              job.at("_entry").value("repository", ""));
      notify(next, "Package ready",
             job.at("_entry").at("name").get<std::string>() + " " +
                 release.at("version").get<std::string>() + " is ready to install.");
    });
    return;
  }
  throw std::runtime_error("Unsupported network job");
}
} // namespace xenon::launcher_next
