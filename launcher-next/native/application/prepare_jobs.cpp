// Game preparation through the out-of-process xenon-prepare tool, and the lanes that run
// long external processes without occupying the launcher's single operation worker.
#include "launcher_service.hpp"
#include "core/archive.hpp"
#include "core/developer_tools.hpp"
#include "core/launcher_paths.hpp"
#include "core/module_manifest.hpp"
#include "core/state_file.hpp"
#include "platform/file_path.hpp"
#include "platform/process.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
namespace xenon::launcher_next {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t log_limit = 8 * 1024 * 1024;
std::string now() {
  return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count());
}
bool active(const Json &job) {
  const auto status = job.value("state", "");
  return status == "queued" || status == "running" || status == "cancelling" ||
         status == "committing";
}
Json &row(Json &rows, const std::string &id) {
  for (auto &value : rows)
    if (value.value("id", "") == id)
      return value;
  throw std::runtime_error("The game or operation no longer exists");
}
fs::path package_hints(const fs::path &module) { return module / "xenon-analysis"; }
// The tool prints one JSON object for --query; compiler chatter may precede it.
Json query_answer(const std::string &output) {
  for (auto end = output.size(); end > 0;) {
    const auto start = output.rfind('\n', end - 1);
    const auto line = output.substr(start == std::string::npos ? 0 : start + 1,
                                    end - (start == std::string::npos ? 0 : start + 1));
    if (!line.empty() && line.front() == '{') {
      auto parsed = Json::parse(line, nullptr, false);
      if (parsed.is_object())
        return parsed;
    }
    if (start == std::string::npos)
      break;
    end = start;
  }
  return nullptr;
}
std::string last_line(const std::string &output) {
  auto end = output.find_last_not_of("\r\n \t");
  if (end == std::string::npos)
    return {};
  const auto start = output.find_last_of('\n', end);
  auto line = output.substr(start == std::string::npos ? 0 : start + 1,
                            end - (start == std::string::npos ? 0 : start + 1) + 1);
  if (line.size() > 600)
    line.resize(600);
  return utf8_text(line);
}
bool toolchain_missing(const std::string &output) {
  for (const auto *marker :
       {"No CMAKE_CXX_COMPILER could be found", "is not able to compile a simple test program",
        "CMAKE_CXX_COMPILER not set", "CreateProcessW error 2)", "'cl' is not recognized",
        "no C++ compiler", "No C++ compiler"})
    if (output.find(marker) != std::string::npos)
      return true;
  return false;
}
struct PrepareFailure : std::runtime_error {
  PrepareFailure(std::string code, int exit, const std::string &message)
      : std::runtime_error(message), code(std::move(code)), exit(exit) {}
  std::string code;
  int exit;
};
PrepareFailure failure(int exit, const std::string &detail, const std::string &output) {
  static constexpr const char *kinds[]{"",
                                       "Preparation options were rejected",
                                       "The game content could not be read",
                                       "Analysis of the game failed",
                                       "Code generation failed",
                                       "Building the native module failed",
                                       "The prepared module failed validation"};
  if ((exit == 1 || exit == 5) && toolchain_missing(output + detail))
    return {"TOOLCHAIN_NOT_FOUND", exit,
            "No usable C++ compiler toolchain was found. Install Visual Studio Build Tools with "
            "the C++ workload (or clang), then retry. " +
                detail};
  const std::string kind =
      exit >= 1 && exit <= 6 ? kinds[exit]
                             : "xenon-prepare stopped with exit code " + std::to_string(exit);
  return {"PREPARE_FAILED", exit, kind + (detail.empty() ? "" : ": " + detail)};
}
} // namespace
bool lane_job_kind(const std::string &kind) {
  return kind == "game.prepare" || kind == "developer.tool";
}
void LauncherService::configure_prepare_tool(const fs::path &override_path) {
  std::lock_guard lock(mutex_);
  prepare_override_ = override_path;
}
fs::path LauncherService::job_directory(const Json &job) const {
  const auto id = job.at("id").get<std::string>();
  if (id.empty() || id.size() > 100 ||
      id.find_first_not_of("0123456789abcdef-") != std::string::npos)
    throw std::runtime_error("Invalid operation identity");
  return job.value("kind", "") == "game.prepare" ? storage_ / "preparation" / "jobs" / id
                                                 : storage_ / "developer" / id;
}
void LauncherService::reserve_job_slot(Json &next) const {
  unsigned pending = 0;
  for (const auto &job : next["jobs"])
    if (active(job))
      ++pending;
  if (pending >= 32)
    throw std::runtime_error("The operation queue is full");
  auto &jobs = next["jobs"];
  while (jobs.size() >= 100) {
    const auto old = std::find_if(jobs.begin(), jobs.end(), [](const auto &job) {
      return !active(job) && !job.value("_cleanup", false);
    });
    if (old == jobs.end())
      break;
    jobs.erase(old);
  }
}
void LauncherService::stop_orphaned_worker(const Json &job) const {
  if (job.value("kind", "") != "game.prepare")
    return;
  // A worker that outlived the launcher stops at the signal file it was started with.
  try {
    const auto directory = job_directory(job);
    if (fs::is_directory(io_path(directory)))
      std::ofstream(io_path(directory / "stop.signal")) << "stop";
  } catch (const std::exception &) {
  }
}
bool LauncherService::needs_preparation(const Json &state, const std::string &game_id) const {
  auto games = state.at("games");
  const auto game = row(games, game_id);
  const auto module_id = game.value("moduleId", "");
  if (module_id.empty()) // only a game prepared without a module is prepared again
    return game.contains("preparation") && game.at("preparation").value("moduleId", "").empty();
  for (const auto &module : state.at("modules"))
    if (module.at("id") == module_id) {
      if (!module.value("enabled", true))
        return false; // the ordinary launch path reports why
      const auto folder = fs::u8path(module.at("path").get<std::string>());
      std::error_code error;
      if (!fs::is_regular_file(package_hints(folder) / "manifest.json", error))
        return false;
      try {
        const auto compatibility = module_compatibility(module.at("manifest"), folder);
        return compatibility.at("issues").empty() &&
               compatibility.at("nativeExtensionPath").get<std::string>().empty();
      } catch (const std::exception &) {
        return false;
      }
    }
  return false;
}
void LauncherService::enqueue_prepare(Json &next, const std::string &game_id, bool launch_after) {
  if (safe_mode_)
    throw std::runtime_error("Restart normally before preparing a game");
  require_library_idle(next, game_id);
  const auto game = row(next["games"], game_id);
  const auto content = game.value("contentPath", "");
  if (content.empty() || !fs::exists(fs::u8path(content)))
    throw std::runtime_error("Game source is missing");
  const auto developer = next.value("developerTools", Json::object());
  ToolSearch search;
  search.override_path = prepare_override_;
  search.saved_path = fs::u8path(next.value("prepareToolPath", ""));
  search.tools_directory = fs::u8path(developer.value("toolsDirectory", ""));
  search.runtime_host = runtime_ ? runtime_->executable() : fs::path{};
  search.launcher_directory = runtime_installation_;
  const auto tool = find_prepare_tool(search);
  if (tool.path.empty())
    throw std::runtime_error(tool.problem);
  auto cache = next["settings"].value("paths/preparationCache", "");
  validate_launcher_path(cache);
  if (cache.empty())
    cache = path_string(storage_ / "prepared");
  const auto feedback = storage_ / "preparation" / "feedback" / game_id;
  Json arguments = Json::array({"--content", content, "--cache-root", cache, "--observations",
                                path_string(feedback / "adaptive-observations.jsonl")});
  const auto add = [&](const char *flag, const std::string &value) {
    arguments.push_back(flag);
    arguments.push_back(value);
  };
  const auto module_id = game.value("moduleId", "");
  std::string module_version;
  if (!module_id.empty()) {
    const auto module = row(next["modules"], module_id);
    if (!module.value("enabled", true))
      throw std::runtime_error("The selected module is disabled");
    const auto folder = fs::u8path(module.at("path").get<std::string>());
    const auto compatibility = module_compatibility(module.at("manifest"), folder);
    if (!compatibility.at("issues").empty())
      throw std::runtime_error(compatibility.at("issues")[0].get<std::string>());
    module_version = module.value("version", "");
    std::error_code error;
    if (fs::is_regular_file(package_hints(folder) / "manifest.json", error)) {
      add("--module", path_string(package_hints(folder)));
      add("--module-id", module_id);
    }
  }
  if (!game.value("titleUpdatePath", "").empty())
    add("--title-update", game.at("titleUpdatePath"));
  if (!developer.value("sourceCheckout", "").empty())
    add("--recomp-root", developer.at("sourceCheckout"));
  reserve_job_slot(next);
  next["jobs"].push_back({{"id", make_id()},
                          {"kind", "game.prepare"},
                          {"title", "Prepare " + game.value("title", std::string("game"))},
                          {"state", "queued"},
                          {"phase", "Waiting"},
                          {"progress", 0},
                          {"createdAt", now()},
                          {"_gameId", game_id},
                          {"_moduleId", module_id},
                          {"_moduleVersion", module_version},
                          {"_launchAfter", launch_after},
                          {"_tool", path_string(tool.path)},
                          {"_arguments", arguments}});
}
void LauncherService::run_prepare(const Json &job,
                                  const std::shared_ptr<std::atomic_bool> &cancel) {
  const auto id = job.at("id").get<std::string>();
  const auto game_id = job.at("_gameId").get<std::string>();
  const auto directory = job_directory(job);
  fs::create_directories(io_path(directory));
  fs::create_directories(io_path(storage_ / "preparation" / "feedback" / game_id));
  std::ofstream log(io_path(directory / "prepare.log"), std::ios::binary | std::ios::app);
  std::size_t logged = 0;
  std::string tail;
  const auto record = [&](std::string_view bytes) {
    if (logged < log_limit) {
      const auto count = std::min(bytes.size(), log_limit - logged);
      log.write(bytes.data(), static_cast<std::streamsize>(count));
      log.flush();
      logged += count;
    }
    tail.append(bytes);
    if (tail.size() > 16384)
      tail.erase(0, tail.size() - 16384);
  };
  ProcessRequest base;
  base.executable = fs::u8path(job.at("_tool").get<std::string>());
  base.working_directory = directory;
  base.cancelled = [&] { return cancel->load(); };
  const auto arguments = job.at("_arguments").get<std::vector<std::string>>();
  const auto query = [&] {
    auto request = base;
    request.arguments = arguments;
    request.arguments.push_back("--query");
    request.timeout = std::chrono::minutes(10);
    std::string output;
    request.output = [&](std::string_view bytes) {
      record(bytes);
      if (output.size() < 1024 * 1024)
        output.append(bytes);
    };
    const auto outcome = run_process(request);
    if (outcome.cancelled || outcome.exit_code == 7)
      throw OperationCancelled();
    if (outcome.timed_out)
      throw PrepareFailure("PREPARE_QUERY_TIMEOUT", -1, "Checking the game took too long");
    const auto answer = query_answer(output);
    if (outcome.exit_code != 0 || !answer.is_object() || !answer.value("ok", false))
      throw failure(outcome.exit_code,
                    answer.is_object() ? answer.value("error", last_line(output))
                                       : last_line(output),
                    output);
    return answer;
  };
  const auto ready = [](const Json &answer) {
    const auto path = answer.value("nativeExtensionPath", std::string());
    std::error_code error;
    return !answer.value("needsPreparation", true) && !path.empty() &&
           fs::is_regular_file(io_path(fs::u8path(path)), error);
  };
  update_job(id, {{"phase", "Checking"}, {"progress", 1}});
  auto answer = query();
  const bool cached = ready(answer);
  if (!cached) {
    update_job(id, {{"phase", "Preparing"}, {"progress", 2}});
    const auto status = directory / "status.json", stop = directory / "stop.signal";
    std::error_code ignored;
    fs::remove(io_path(stop), ignored);
    auto request = base;
    request.arguments = arguments;
    for (const auto &value : {std::string("--status-file"), path_string(status),
                              std::string("--stop-signal"), path_string(stop)})
      request.arguments.push_back(value);
    request.output = record;
    request.stop_grace = std::chrono::seconds(10);
    request.request_stop = [&] { std::ofstream(io_path(stop)) << "stop"; };
    auto read_at = Clock::time_point{};
    int progress = 2;
    std::string task, tool_error;
    const auto read_status = [&](bool force) {
      if (!force && Clock::now() - read_at < std::chrono::milliseconds(250))
        return;
      read_at = Clock::now();
      try {
        if (!fs::is_regular_file(io_path(status)))
          return;
        const auto report = read_document(status, 1024 * 1024);
        tool_error = report.value("error", "");
        const auto text = report.value("task", report.value("phase", ""));
        const auto percent = std::clamp(static_cast<int>(report.value("percent", 0.0)), 0, 99);
        if (percent <= progress && text == task)
          return;
        progress = std::max(progress, percent);
        task = text;
        update_job(id, {{"phase", task.empty() ? "Preparing" : task}, {"progress", progress}});
      } catch (const std::exception &) { // the tool replaces the file while we read it
      }
    };
    request.poll = [&] { read_status(false); };
    const auto outcome = run_process(request);
    read_status(true);
    if (outcome.cancelled || outcome.exit_code == 7 || cancel->load())
      throw OperationCancelled();
    if (outcome.exit_code != 0)
      throw failure(outcome.exit_code, tool_error.empty() ? last_line(tail) : tool_error, tail);
    // The tool is the authority on what it built.
    answer = query();
    if (!ready(answer))
      throw PrepareFailure("PREPARE_RESULT_MISSING", 0,
                           "Preparation finished but no usable native module was reported");
  }
  const auto extension = answer.at("nativeExtensionPath").get<std::string>();
  if (install_observer_)
    install_observer_(id, "Prepared");
  complete_job(id, [&](Json &next) {
    auto &game = row(next["games"], game_id);
    game["preparation"] = {{"schemaVersion", 1},
                           {"nativeExtensionPath", extension},
                           {"cacheKey", answer.value("cacheKey", "")},
                           {"titleId", answer.value("titleId", "")},
                           {"mediaId", answer.value("mediaId", "")},
                           {"effectiveImageHash", answer.value("effectiveImageHash", "")},
                           {"moduleId", job.value("_moduleId", "")},
                           {"moduleVersion", job.value("_moduleVersion", "")},
                           {"outcome", cached ? "cacheHit" : "prepared"},
                           {"preparedAt", now()}};
    auto &operation = row(next["jobs"], id);
    operation["outcome"] = cached ? "cacheHit" : "prepared";
    if (!job.value("_launchAfter", false))
      notify(next, "Game prepared", game.value("title", std::string()), "success",
             {{"type", "navigate"}, {"page", "Library"}, {"targetId", game_id}});
  });
  if (!job.value("_launchAfter", false))
    return;
  std::lock_guard lock(mutex_);
  if (jobs_stopping_)
    return;
  auto next = state_;
  try {
    if (safe_mode_ || !runtime_ || !runtime_->available())
      throw std::runtime_error("The Xenon runtime adapter is not connected");
    require_library_idle(next, game_id);
    next["session"] = runtime_->launch(launch_configuration(next, game_id, extension));
    dismissed_session_.clear();
  } catch (const std::exception &error) {
    // Preparation succeeded; a failed launch is reported as its own problem.
    row(next["jobs"], id)["warning"] = error.what();
    notify(next, "The game was prepared but could not start", error.what(), "error",
           {{"type", "navigate"}, {"page", "Library"}, {"targetId", game_id}});
  }
  next["revision"] = state_["revision"].get<std::int64_t>() + 1;
  persist(next);
  state_ = std::move(next);
}
void LauncherService::lane_worker(Lane &lane, const std::string &kind) noexcept {
  for (;;) {
    Json job;
    std::shared_ptr<std::atomic_bool> cancel;
    try {
      const auto waiting = [&](const Json &value) {
        return value.value("kind", "") == kind && value.value("state", "") == "queued";
      };
      {
        std::unique_lock lock(mutex_);
        jobs_changed_.wait(lock, [&] {
          return jobs_stopping_ ||
                 std::any_of(state_["jobs"].begin(), state_["jobs"].end(), waiting);
        });
        if (jobs_stopping_)
          return;
        auto next = state_;
        auto found = std::find_if(next["jobs"].begin(), next["jobs"].end(), waiting);
        (*found)["state"] = "running";
        (*found)["phase"] = "Starting";
        (*found)["startedAt"] = now();
        job = *found;
        next["revision"] = state_["revision"].get<std::int64_t>() + 1;
        persist(next);
        state_ = std::move(next);
        lane.running = job.at("id");
        lane.cancel = std::make_shared<std::atomic_bool>(false);
        cancel = lane.cancel;
      }
      try {
        if (kind == "game.prepare")
          run_prepare(job, cancel);
        else
          run_developer(job, cancel);
      } catch (const std::exception &error) {
        bool stopping = false;
        {
          std::lock_guard lock(mutex_);
          stopping = jobs_stopping_;
        }
        const bool cancelled = dynamic_cast<const OperationCancelled *>(&error) != nullptr;
        Json fields = {
            {"state", stopping ? "interrupted" : cancelled ? "cancelled" : "failed"},
            {"phase", stopping ? "Interrupted" : cancelled ? "Cancelled" : "Failed"},
            {"error", stopping    ? "Operation paused when the launcher closed. Retry when ready."
                      : cancelled ? "Operation cancelled. Previously saved launcher data was kept."
                                  : error.what()},
            {"endedAt", now()}};
        if (const auto *prepare = dynamic_cast<const PrepareFailure *>(&error)) {
          fields["errorCode"] = prepare->code;
          fields["exitCode"] = prepare->exit;
        }
        update_job(job.at("id"), fields);
      }
    } catch (const std::exception &error) {
      std::lock_guard lock(mutex_);
      if (job.contains("id"))
        try {
          auto &value = row(state_["jobs"], job.at("id"));
          value["state"] = "failed";
          value["phase"] = "Failed";
          value["error"] = std::string("Could not save operation state: ") + error.what();
        } catch (...) {
        }
      std::ofstream(storage_ / "renderer.log", std::ios::app)
          << "Process worker: " << error.what() << '\n';
    }
    std::lock_guard lock(mutex_);
    lane.running.clear();
    lane.cancel.reset();
  }
}
} // namespace xenon::launcher_next
