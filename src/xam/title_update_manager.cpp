#include "xenon/xam/title_update_manager.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#include <vector>

#include "xenon/filesystem/stfs_package.hpp"
#include "xenon/filesystem/title_update_file.hpp"
#include "xenon/filesystem/xex_metadata.hpp"
#include "xenon/xbox/xex_loader.hpp"

namespace xenon::xam {

void TitleUpdateManager::initialize() {
  if (initialized_) return;
  initialized_ = true;
}

std::vector<std::unique_ptr<TitleUpdateContent>>
TitleUpdateManager::discover_title_updates(
    const std::filesystem::path& search_path,
    std::uint32_t title_id) const {
  
  std::vector<std::unique_ptr<TitleUpdateContent>> updates;
  const auto add = [&](const std::filesystem::path& path, bool named_by_user) {
    if (auto found = load_title_update(path, title_id, named_by_user)) {
      auto update = std::make_unique<TitleUpdateContent>(std::move(*found));
      update->status = ContentStatus::Available;
      updates.push_back(std::move(update));
    }
  };

  std::error_code ec;
  if (std::filesystem::is_regular_file(search_path, ec)) {
    add(search_path, true);
  } else if (std::filesystem::is_directory(search_path, ec)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             search_path, std::filesystem::directory_options::skip_permission_denied)) {
      if (!entry.is_regular_file()) continue;
      // Downloaded packages have no extension to go by.
      auto extension = entry.path().extension().string();
      std::transform(extension.begin(), extension.end(), extension.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      if (extension == ".xex" || extension == ".xexp" ||
          filesystem::is_xcontent_package_file(entry.path())) {
        add(entry.path(), false);
      }
    }
  }

  // Sort by version (newest first)
  std::sort(updates.begin(), updates.end(),
            [](const auto& a, const auto& b) {
              return is_newer_version(a->version, b->version);
            });
  
  return updates;
}

TitleUpdateValidation TitleUpdateManager::validate_title_update(
    const TitleUpdateContent& title_update,
    const BaseGameContent& base_game) const {
  
  TitleUpdateValidation result{};
  
  // Validate title ID match
  result.title_id_matches = (title_update.title_id == base_game.title_id);
  if (!result.title_id_matches) {
    result.error_message = "Title ID mismatch";
    return result;
  }
  
  // Validate media ID compatibility
  // Title updates typically support specific base media IDs
  result.media_id_compatible = true;  // Basic check
  if (title_update.supported_base_executable != 0 &&
      title_update.supported_base_executable != base_game.media_id) {
    result.media_id_compatible = false;
    result.error_message = "Media ID not supported by this title update";
  }
  
  // Validate version compatibility
  // Title update base_version should be <= base game version
  result.version_compatible = true;
  if (base_game.execution_info.version.value != 0) {
    if (is_newer_version(title_update.base_version, 
                         base_game.execution_info.version)) {
      result.version_compatible = false;
      result.error_message = "Base game version too old for this title update";
    }
  }
  
  // Check if base executable is supported
  result.base_executable_supported = result.media_id_compatible;
  
  // Overall validity
  result.is_valid = result.title_id_matches &&
                   result.media_id_compatible &&
                   result.version_compatible &&
                   result.base_executable_supported;
  
  if (result.is_valid) {
    result.error_message = "Compatible";
  }
  
  return result;
}

std::unique_ptr<TitleUpdateContent> TitleUpdateManager::select_best_title_update(
    const std::vector<std::unique_ptr<TitleUpdateContent>>& candidates,
    const BaseGameContent& base_game) const {
  
  if (candidates.empty()) {
    return nullptr;
  }
  
  // Find the newest compatible title update
  for (const auto& candidate : candidates) {
    auto validation = validate_title_update(*candidate, base_game);
    if (validation.is_valid) {
      auto selected = std::make_unique<TitleUpdateContent>(*candidate);
      selected->is_compatible = true;
      selected->is_selected = true;
      return selected;
    }
  }
  
  return nullptr;
}

std::optional<TitleUpdateContent> TitleUpdateManager::load_title_update(
    const std::filesystem::path& path,
    std::uint32_t expected_title_id,
    bool named_by_user) const {
  // A package states its title and media in its own header.
  std::optional<filesystem::StfsPackageMetadata> package;
  if (filesystem::is_xcontent_package_file(path)) {
    filesystem::StfsPackageMetadata metadata{};
    if (filesystem::read_stfs_metadata(path, metadata) != filesystem::FsError::None ||
        metadata.content_type != filesystem::XboxContentType::TitleUpdate) {
      return std::nullopt;
    }
    package = std::move(metadata);
  }

  std::vector<std::byte> patch;
  std::string error;
  if (!filesystem::read_title_update_payload(path, patch, error)) return std::nullopt;
  filesystem::XexMetadata header{};
  if (filesystem::parse_xex_metadata(patch, header) != filesystem::FsError::None ||
      (header.module_flags & xbox::module_flags::kModulePatch) == 0u) {
    return std::nullopt;
  }

  std::uint32_t title_id = 0;
  std::uint32_t media_id = 0;
  if (package) {
    title_id = package->execution_info.title_id;
    media_id = package->execution_info.media_id;
  } else if (header.execution_info) {
    title_id = header.execution_info->title_id;
    media_id = header.execution_info->media_id;
  } else if (named_by_user) {
    title_id = expected_title_id;
  } else {
    return std::nullopt;
  }
  if (expected_title_id != 0 && title_id != expected_title_id) return std::nullopt;

  // The delta descriptor says which version the patch makes from which.
  filesystem::XexVersion version{};
  filesystem::XexVersion base_version{};
  xbox::XexDeltaPatchDescriptor descriptor{};
  if (xbox::read_title_update_descriptor(patch, descriptor)) {
    version = filesystem::decode_xex_version(descriptor.target_version.value);
    base_version = filesystem::decode_xex_version(descriptor.source_version.value);
  } else if (header.execution_info) {
    version = header.execution_info->version;
    base_version = header.execution_info->base_version;
  } else {
    return std::nullopt;
  }

  TitleUpdateContent tu{};
  tu.id = filesystem::format_xbox_id(title_id) + "_TU_" + version.to_string();
  tu.display_name = "Title Update " + version.to_string();
  tu.source_path = path;
  tu.effective_path = path;
  tu.size_bytes = std::filesystem::file_size(path);
  tu.title_id = title_id;
  tu.media_id = media_id;
  tu.version = version;
  tu.base_version = base_version;
  tu.supported_base_executable = media_id;
  tu.read_only = true;
  tu.status = ContentStatus::Available;

  return tu;
}

bool TitleUpdateManager::is_newer_version(
    const filesystem::XexVersion& a,
    const filesystem::XexVersion& b) noexcept {
  
  if (a.major != b.major) return a.major > b.major;
  if (a.minor != b.minor) return a.minor > b.minor;
  if (a.build != b.build) return a.build > b.build;
  return a.qfe > b.qfe;
}

}  // namespace xenon::xam
