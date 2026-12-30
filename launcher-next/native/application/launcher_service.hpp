#pragma once
#include "adapters/runtime_adapter.hpp"
#include "adapters/host_services.hpp"
#include "platform/http.hpp"
#include "capture_index.hpp"
#include "platform/storage_lock.hpp"
#include "platform/desktop.hpp"
#include "core/recovery.hpp"
#include "core/presence.hpp"
#include <filesystem>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <functional>
#include <map>

namespace xenon::launcher_next {
using Json = nlohmann::json;
class LauncherService {
public:
  explicit LauncherService(
      std::filesystem::path storage, bool safe_mode = false,
      std::filesystem::path fixture_host = {},
      std::function<void(const std::string &, const std::string &)> install_observer = {},
      std::shared_ptr<IHttpClient> http = platform_http(),
      std::unique_ptr<IPresenceTransport> presence_transport = {});
  ~LauncherService();
  Json request(const Json &request);
  Json snapshot();
  // Observer must only enqueue work; called while the service state is locked.
  void observe_changes(std::function<void(std::int64_t)> observer);
  Json presentation_settings() const;
  void configure_update_installation(const std::filesystem::path &installation);
  void configure_runtime(const std::filesystem::path &installation,
                         const std::filesystem::path &explicit_host = {});
  std::filesystem::path prepare_update_installation(ProcessIdentity parent);
  // --prepare-tool / XENON_PREPARE_TOOL: takes precedence over every discovered location.
  void configure_prepare_tool(const std::filesystem::path &override_path);
  void update_handoff_failed(const std::string &message);
  std::optional<std::filesystem::path> asset_path(const std::string &category,
                                                  const std::string &id) const;
  const std::filesystem::path &storage() const { return storage_; }

private:
  void cache_catalog_art(Json &entry, const std::shared_ptr<std::atomic_bool> &cancel);
  Json execute(const std::string &command, const Json &payload);
  void persist(const Json &next);
  void load();
  void validate(const Json &state) const;
  void notify(Json &next, const std::string &title, const std::string &message,
              const std::string &severity = "info", Json action = Json::object(),
              bool program_title = true);
  void poll_runtime();
  Json project() const;
  Json community_state() const;
  Json launch_configuration(const Json &state, const std::string &game_id,
                            const std::string &prepared_extension = "") const;
  std::unique_ptr<IRuntimeAdapter> configured_runtime(const Json &state) const;
  void enqueue_install(Json &next, const std::filesystem::path &source);
  void recover_install_jobs();
  void jobs_worker() noexcept;
  void run_install(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void update_job(const std::string &id, const Json &fields);
  void cleanup_install(const Json &job);
  void register_installed_module(Json &next, const Json &definition,
                                 const std::filesystem::path &module_path,
                                 const std::string &repository);
  void migrate_repositories();
  void execute_repositories(Json &next, const std::string &command, const Json &data);
  // Long-running external processes. Each lane runs one job at a time on its own thread.
  struct Lane {
    std::thread thread;
    std::string running;
    std::shared_ptr<std::atomic_bool> cancel;
  };
  void lane_worker(Lane &lane, const std::string &kind) noexcept;
  void reserve_job_slot(Json &next) const;
  void stop_orphaned_worker(const Json &job) const;
  bool needs_preparation(const Json &state, const std::string &game_id) const;
  void enqueue_prepare(Json &next, const std::string &game_id, bool launch_after);
  void run_prepare(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void configure_developer(Json &next, const Json &data);
  void enqueue_developer(Json &next, const Json &data);
  void run_developer(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void open_developer_output(const Json &state, const std::string &job_id);
  void project_developer(Json &result) const;
  void load_developer_history();
  std::filesystem::path job_directory(const Json &job) const;
  void load_online_state();
  void project_online(Json &result) const;
  void enqueue_network(Json &next, const std::string &kind, const std::string &module_id = "");
  void run_network(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void fail_network(const Json &job, const std::string &message);
  void apply_online_error(Json &next, const Json &job, const std::string &message);
  void cleanup_download(const Json &job);
  void complete_job(const std::string &id, const std::function<void(Json &)> &mutation,
                    bool finish = true);
  void enqueue_library(Json &next, const std::string &kind, const Json &data);
  void run_library(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void cleanup_library(const Json &job);
  void require_library_idle(const Json &state, const std::string &game_id) const;
  void execute_media(Json &next, const std::string &command, const Json &data);
  void enqueue_migration(Json &next, const std::string &kind, const Json &data);
  void run_migration(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void recover_migrations();
  void enqueue_service(Json &next, const std::string &command, Json data);
  void run_service(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  Json prepare_cache_relocation(const Json &next, const Json &data);
  void run_cache_relocation(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void cleanup_cache_relocation(const Json &job);
  void run_module_scan(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void require_module_idle(const Json &state, const std::string &id,
                           const std::string &ignore_job = "") const;
  Json prepare_module_uninstall(Json &next, const std::string &id);
  void run_module_uninstall(const Json &job, const std::shared_ptr<std::atomic_bool> &cancel);
  void refresh_module_presentations(Json &next);
  Json fetch_json(const std::string &url, const std::shared_ptr<std::atomic_bool> &cancel);
  std::filesystem::path storage_;
  StorageLock storage_lock_;
  RecoveryState recovery_;
  std::unique_ptr<PresenceService> presence_;
  Json state_;
  bool safe_mode_ = false;
  std::unique_ptr<IRuntimeAdapter> runtime_;
  std::filesystem::path runtime_installation_, runtime_override_, prepare_override_;
  struct ToolOutput {
    std::string tail;
    bool truncated = false;
  };
  std::map<std::string, ToolOutput> tool_output_;
  Lane prepare_lane_, tool_lane_;
  bool fixture_runtime_mode_ = false;
  std::unique_ptr<IHostServices> host_services_;
  std::string dismissed_session_;
  mutable std::mutex mutex_;
  std::condition_variable jobs_changed_;
  std::thread job_worker_;
  bool jobs_stopping_ = false;
  std::string running_job_;
  std::shared_ptr<std::atomic_bool> cancel_job_;
  std::function<void(const std::string &, const std::string &)> install_observer_;
  std::shared_ptr<IHttpClient> http_;
  bool online_initialized_ = false;
  std::function<void(std::int64_t)> state_observer_;
  mutable CaptureIndex captures_;
  std::filesystem::path update_installation_;
  bool update_preparing_ = false;
};
std::filesystem::path default_storage();
std::string path_string(const std::filesystem::path &path);
bool network_job_kind(const std::string &kind);
bool migration_job_kind(const std::string &kind);
bool library_job_kind(const std::string &kind);
bool lane_job_kind(const std::string &kind);
bool supported_job_kind(const std::string &kind);
} // namespace xenon::launcher_next
