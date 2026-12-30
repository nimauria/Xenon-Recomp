// The developer area: every Xenon command line tool as a cancellable launcher job.
#include "launcher_service.hpp"
#include "core/developer_tools.hpp"
#include "core/archive.hpp"
#include "core/launcher_paths.hpp"
#include "core/state_file.hpp"
#include "platform/desktop.hpp"
#include "platform/file_path.hpp"
#include "platform/process.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
namespace xenon::launcher_next {
namespace fs = std::filesystem;
namespace {
using Clock = std::chrono::steady_clock;
constexpr std::size_t log_limit = 8 * 1024 * 1024, tail_limit = 64 * 1024, history_limit = 4096;
std::string now() {
  return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count());
}
ToolSearch tool_search(const Json &state, const fs::path &runtime, const fs::path &installation) {
  const auto developer = state.value("developerTools", Json::object());
  ToolSearch search;
  search.tools_directory = fs::u8path(developer.value("toolsDirectory", ""));
  search.source_checkout = fs::u8path(developer.value("sourceCheckout", ""));
  search.runtime_host = runtime;
  search.launcher_directory = installation;
  return search;
}
// Resolves the program and, for Python tools, the script it runs.
std::pair<fs::path, fs::path> resolve(const Json &tool, const Json &state,
                                      const ToolSearch &search) {
  const auto type = tool.at("type").get<std::string>();
  std::error_code error;
  if (type == "runtime")
    return {!search.runtime_host.empty() && fs::is_regular_file(search.runtime_host, error)
                ? search.runtime_host
                : find_native_tool(search, tool.at("executable")),
            {}};
  if (type == "python") {
    if (search.source_checkout.empty())
      return {};
    const auto script =
        search.source_checkout / fs::u8path(tool.at("script").get<std::string>());
    if (!fs::is_regular_file(script, error))
      return {};
    const auto developer = state.value("developerTools", Json::object());
    return {find_python(fs::u8path(developer.value("pythonPath", ""))), script};
  }
  return {find_native_tool(search, tool.at("executable")), {}};
}
} // namespace
void LauncherService::configure_developer(Json &next, const Json &data) {
  auto developer = next.value("developerTools", Json::object());
  for (const auto *key : {"toolsDirectory", "sourceCheckout", "pythonPath", "prepareToolPath"}) {
    if (!data.contains(key))
      continue;
    const auto value = data.at(key).get<std::string>();
    validate_launcher_path(value);
    if (!value.empty()) {
      const bool folder = std::string(key) == "toolsDirectory" ||
                          std::string(key) == "sourceCheckout";
      if (folder ? !fs::is_directory(fs::u8path(value))
                 : !fs::is_regular_file(fs::u8path(value)))
        throw std::runtime_error(folder ? "Choose an existing folder"
                                        : "Choose an existing executable");
    }
    if (std::string(key) == "prepareToolPath")
      next["prepareToolPath"] = value;
    else
      developer[key] = value;
  }
  next["developerTools"] = developer;
}
void LauncherService::enqueue_developer(Json &next, const Json &data) {
  if (safe_mode_)
    throw std::runtime_error("Restart normally before running developer tools");
  if (!next["settings"].value("developer/modeEnabled", false))
    throw std::runtime_error("Enable developer mode before running developer tools");
  const auto &tool = developer_tool(data.at("tool").get<std::string>());
  auto invocation = build_tool_arguments(tool, data.value("values", Json::object()));
  if (invocation.writes && !data.value("confirmed", false))
    throw std::runtime_error("Confirm that this tool may write or overwrite files");
  auto search = tool_search(next, runtime_ ? runtime_->executable() : fs::path{},
                            runtime_installation_);
  const auto [program, script] = resolve(tool, next, search);
  if (program.empty())
    throw std::runtime_error(tool.at("type") == "python"
                                 ? "Configure the Xenon source folder and a Python interpreter"
                                 : "That tool was not found. Choose the folder that holds the "
                                   "Xenon tools.");
  if (!script.empty())
    invocation.arguments.insert(invocation.arguments.begin(), path_string(script));
  reserve_job_slot(next);
  const auto id = make_id();
  const auto output = invocation.output_folder.empty() ? storage_ / "developer" / id
                                                       : invocation.output_folder;
  next["jobs"].push_back({{"id", id},
                          {"kind", "developer.tool"},
                          {"title", tool.at("id")},
                          {"toolId", tool.at("id")},
                          {"state", "queued"},
                          {"phase", "Waiting"},
                          {"progress", 0},
                          {"createdAt", now()},
                          {"commandLine", display_command(program, invocation.arguments)},
                          {"outputFolder", path_string(output)},
                          {"_request", data},
                          {"_tool", path_string(program)},
                          {"_checkout", script.empty() ? "" : path_string(search.source_checkout)},
                          {"_arguments", invocation.arguments}});
}
void LauncherService::run_developer(const Json &job,
                                    const std::shared_ptr<std::atomic_bool> &cancel) {
  const auto id = job.at("id").get<std::string>();
  const auto directory = job_directory(job);
  fs::create_directories(io_path(directory));
  std::ofstream log(io_path(directory / "output.log"), std::ios::binary);
  std::size_t logged = 0, total = 0, published = 0;
  auto published_at = Clock::time_point{};
  ProcessRequest request;
  request.executable = fs::u8path(job.at("_tool").get<std::string>());
  request.arguments = job.at("_arguments").get<std::vector<std::string>>();
  const auto checkout = job.value("_checkout", std::string());
  request.working_directory = checkout.empty() ? directory : fs::u8path(checkout);
  request.environment = {{"PYTHONIOENCODING", "utf-8"}, {"PYTHONUNBUFFERED", "1"}};
  request.cancelled = [&] { return cancel->load(); };
  const auto publish = [&](bool force) {
    if (total == published || (!force && Clock::now() - published_at <
                                             std::chrono::milliseconds(300)))
      return;
    published = total;
    published_at = Clock::now();
    update_job(id, {{"phase", "Running"}, {"outputBytes", total}});
  };
  request.output = [&](std::string_view bytes) {
    total += bytes.size();
    if (logged < log_limit) {
      const auto count = std::min(bytes.size(), log_limit - logged);
      log.write(bytes.data(), static_cast<std::streamsize>(count));
      log.flush();
      logged += count;
    }
    std::lock_guard lock(mutex_);
    auto &output = tool_output_[id];
    output.tail.append(bytes);
    if (output.tail.size() > tail_limit) {
      output.tail.erase(0, output.tail.size() - tail_limit);
      output.truncated = true;
    }
  };
  request.poll = [&] { publish(false); };
  update_job(id, {{"phase", "Running"}, {"progress", 0}});
  const auto outcome = run_process(request);
  publish(true);
  if (outcome.cancelled || cancel->load())
    throw OperationCancelled();
  update_job(id, {{"exitCode", outcome.exit_code}});
  if (outcome.exit_code != 0)
    throw std::runtime_error("The tool exited with code " + std::to_string(outcome.exit_code));
  complete_job(id, [](Json &) {});
}
void LauncherService::open_developer_output(const Json &state, const std::string &job_id) {
  for (const auto &job : state.at("jobs"))
    if (job.value("id", "") == job_id && job.value("kind", "") == "developer.tool") {
      auto folder = fs::u8path(job.value("outputFolder", ""));
      if (!fs::is_directory(folder))
        folder = job_directory(job);
      if (!fs::is_directory(folder))
        throw std::runtime_error("The folder no longer exists");
      open_desktop_target(path_string(folder));
      return;
    }
  throw std::runtime_error("The operation no longer exists");
}
void LauncherService::load_developer_history() {
  std::set<std::string> known;
  for (const auto &job : state_["jobs"]) {
    known.insert(job.value("id", ""));
    if (job.value("kind", "") != "developer.tool")
      continue;
    try {
      const auto file = job_directory(job) / "output.log";
      if (!fs::is_regular_file(io_path(file)))
        continue;
      tool_output_[job.at("id")] = {read_text_tail(file, tail_limit),
                                    fs::file_size(io_path(file)) > tail_limit};
    } catch (const std::exception &) { // history without output stays listed
    }
  }
  // Directories of operations that were cleared from history.
  for (const auto &root : {storage_ / "developer", storage_ / "preparation" / "jobs"}) {
    std::error_code error;
    std::vector<fs::path> orphans;
    for (fs::directory_iterator it(io_path(root), error), end; !error && it != end;
         it.increment(error)) {
      const auto name = path_string(it->path().filename());
      if (!known.contains(name) && it->is_directory(error) && !it->is_symlink(error) &&
          name.find_first_not_of("0123456789abcdef-") == std::string::npos)
        orphans.push_back(it->path());
    }
    for (const auto &orphan : orphans)
      fs::remove_all(orphan, error);
  }
}
void LauncherService::project_developer(Json &result) const {
  const auto developer = state_.value("developerTools", Json::object());
  auto search = tool_search(state_, runtime_ ? runtime_->executable() : fs::path{},
                            runtime_installation_);
  search.override_path = prepare_override_;
  search.saved_path = fs::u8path(state_.value("prepareToolPath", ""));
  const auto prepare = find_prepare_tool(search);
  Json report = {{"toolsDirectory", developer.value("toolsDirectory", "")},
                 {"sourceCheckout", developer.value("sourceCheckout", "")},
                 {"pythonPath", developer.value("pythonPath", "")},
                 {"prepareToolPath", state_.value("prepareToolPath", "")},
                 {"prepare",
                  {{"available", !prepare.path.empty()},
                   {"path", path_string(prepare.path)},
                   {"source", prepare.source},
                   {"problem", prepare.problem}}},
                 {"tools", Json::array()}};
  if (state_.at("settings").value("developer/modeEnabled", false))
    for (const auto &tool : developer_tool_definitions_list()) {
      const auto program = resolve(tool, state_, search).first;
      report["tools"].push_back({{"id", tool.at("id")},
                                 {"available", !program.empty()},
                                 {"path", path_string(program)}});
    }
  result["developer"] = std::move(report);
  // The newest operations carry their output; older ones a short tail.
  auto &jobs = result["jobs"];
  unsigned recent = 0;
  for (auto job = jobs.rbegin(); job != jobs.rend(); ++job) {
    const auto found = tool_output_.find(job->value("id", ""));
    if (found == tool_output_.end())
      continue;
    const auto limit = job->value("state", "") == "running" || recent++ < 3 ? tail_limit
                                                                            : history_limit;
    const auto &tail = found->second.tail;
    const auto start = tail.size() > limit ? tail.size() - limit : 0;
    (*job)["output"] = utf8_text(std::string_view(tail).substr(start));
    (*job)["outputTruncated"] = found->second.truncated || start > 0;
  }
}
} // namespace xenon::launcher_next
