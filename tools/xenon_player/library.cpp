#include "xenon_player/library.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <system_error>
#include <utility>

#include "content_source.hpp"
#include "support/utf8_path.hpp"
#include "xenon/filesystem/stfs_package.hpp"
#include "xenon/filesystem/title_update_file.hpp"
#include "xenon/xbox/xex_loader.hpp"

namespace xenon::player {
namespace {

namespace fs = std::filesystem;
using filesystem::XboxContentType;
using package::safe_file_name;
using tool_support::path_text;

constexpr const char* kGame = "Game";
constexpr const char* kAddOns = "DLC";
constexpr const char* kUpdates = "Updates";

std::string lower(std::string text) {
  for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

bool same_path(const fs::path& a, const fs::path& b) {
  std::error_code ec;
  return fs::equivalent(a, b, ec);
}

std::vector<fs::path> entries_of(const fs::path& folder) {
  std::vector<fs::path> entries;
  std::error_code ec;
  for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec))
    entries.push_back(it->path());
  std::sort(entries.begin(), entries.end());
  return entries;
}

std::vector<fs::path> files_below(const fs::path& folder) {
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code type;
    if (it->is_regular_file(type)) files.push_back(it->path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

bool is_disc_image(const fs::path& file) {
  const auto extension = lower(path_text(file.extension()));
  return extension == ".iso" || extension == ".xgd";
}

bool is_extracted_disc(const fs::path& folder) {
  std::error_code ec;
  if (!fs::is_directory(folder, ec)) return false;
  for (const auto& entry : entries_of(folder))
    if (lower(path_text(entry.filename())) == "default.xex" && fs::is_regular_file(entry, ec)) return true;
  return false;
}

// A disc copy's executable, from an image or an extracted folder.
bool read_disc(const fs::path& path, xbox::XexImage& image, std::string& error) {
  runtime_host::BaseContent content;
  return runtime_host::load_base_content(path, content, error) &&
         xbox::parse_xex_image(content.xex_bytes, image, &error);
}

enum class Kind { Other, Disc, AddOn, Update, Unsupported };

struct Recognised {
  Kind kind{Kind::Other};
  std::uint32_t title_id{};
  std::string display_name;
  std::string content_id;
};

Recognised recognise(const fs::path& path) {
  Recognised result;
  std::error_code ec;
  if (is_extracted_disc(path) || (fs::is_regular_file(path, ec) && is_disc_image(path))) {
    xbox::XexImage image;
    std::string error;
    if (!read_disc(path, image, error)) return result;
    return {Kind::Disc, image.title_id, {}, {}};
  }
  if (!fs::is_regular_file(path, ec)) return result;
  if (filesystem::is_xcontent_package_file(path)) {
    filesystem::StfsPackageMetadata metadata;
    if (!filesystem::succeeded(filesystem::read_stfs_metadata(path, metadata))) return result;
    result.title_id = metadata.execution_info.title_id;
    result.display_name = metadata.display_name;
    // Packages made by some tools carry no ID.
    if (metadata.content_id_hex.find_first_not_of('0') != std::string::npos) result.content_id = metadata.content_id_hex;
    switch (metadata.content_type) {
      case XboxContentType::MarketplaceContent:
      case XboxContentType::Publisher: result.kind = Kind::AddOn; break;
      case XboxContentType::TitleUpdate: result.kind = Kind::Update; break;
      case XboxContentType::GamesOnDemand:
      case XboxContentType::InstalledGame:
      case XboxContentType::Xbox360Title:
      case XboxContentType::ArcadeTitle: result.kind = Kind::Unsupported; break;
      default: break;
    }
    if (result.display_name.empty())
      result.display_name = result.kind == Kind::Update ? "Title Update" : path_text(path.filename());
    return result;
  }
  if (lower(path_text(path.extension())) == ".xexp") {
    std::vector<std::byte> patch;
    std::string error;
    xbox::XexImage image;
    if (filesystem::read_title_update_payload(path, patch, error) && xbox::parse_xex_image(patch, image, &error))
      return {Kind::Update, image.title_id, "Title Update", {}};
  }
  return result;
}

// Moves a file or folder into `folder`, which may have to be created.
// Between drives a rename is impossible; the copy is then complete before it
// gets its name, and the original stays.
bool move_into(fs::path source, const fs::path& folder, fs::path& destination, bool& copied, std::string& error) {
  std::error_code ec;
  destination = folder / source.filename();
  // The file itself has the name its folder is to get.
  if (same_path(source, folder)) {
    auto aside = source;
    aside += ".moving";
    if (!fs::exists(fs::symlink_status(aside, ec))) fs::rename(source, aside, ec);
    else ec = std::make_error_code(std::errc::file_exists);
    if (ec) {
      error = ec.message();
      return false;
    }
    std::error_code ignored;
    fs::create_directory(folder, ec);
    if (!ec) fs::rename(aside, destination, ec);
    if (ec) {
      error = ec.message();
      fs::remove(folder, ignored);
      fs::rename(aside, source, ignored);
      return false;
    }
    copied = false;
    return true;
  }
  fs::create_directories(folder, ec);
  if (ec) {
    error = "the folder " + path_text(folder) + " cannot be created: " + ec.message();
    return false;
  }
  if (fs::exists(fs::symlink_status(destination, ec))) {
    error = path_text(destination) + " already exists";
    return false;
  }
  copied = false;
  fs::rename(source, destination, ec);
  if (!ec) return true;
  if (ec != std::errc::cross_device_link) {
    error = ec.message();
    return false;
  }
  auto partial = destination;
  partial += ".partial";
  fs::remove_all(partial, ec);
  fs::copy(source, partial, fs::copy_options::recursive, ec);
  if (!ec) fs::rename(partial, destination, ec);
  if (ec) {
    error = ec.message();
    std::error_code ignored;
    fs::remove_all(partial, ignored);
    return false;
  }
  copied = true;
  return true;
}

class Organiser {
 public:
  Organiser(const package::Manifest& manifest, const LibraryFolders& folders, const Report& report)
      : manifest_(manifest), folders_(folders), report_(report) {
    for (const char* folder : {kAddOns, kUpdates})
      for (const auto& file : files_below(folders_.root / folder))
        if (const auto known = recognise(file); !known.content_id.empty()) filed_.emplace(known.content_id, file);
  }

  void run() {
    for (const auto& drop : folders_.drops) collect(drop);
    // Files put straight into the right folder, but not yet in one of their
    // own.
    for (const char* folder : {kAddOns, kUpdates})
      for (const auto& entry : entries_of(folders_.root / folder)) {
        std::error_code ec;
        if (fs::is_regular_file(entry, ec)) file_away(entry, false);
      }
  }

 private:
  void collect(const fs::path& drop) {
    const bool own = same_path(drop, folders_.root);
    for (const auto& entry : entries_of(drop)) {
      const auto name = lower(path_text(entry.filename()));
      std::error_code ec;
      if (fs::is_directory(entry, ec)) {
        if (same_path(entry, folders_.root)) continue;
        if (own && is_package_folder(name)) continue;
        if (is_extracted_disc(entry)) {
          file_away(entry, true);
        } else if (own || name == "dlc" || name == "updates" || name == "game" ||
                   name == lower(package::title_id_text(manifest_.title_id))) {
          // Anything in the package's own folder was put there for it. Beside
          // a single-program package, only a folder made for these files or
          // copied from a console's drive (<title ID>/<content type>/<package>)
          // is searched; the others may belong to other programs.
          for (const auto& file : files_below(entry)) file_away(file, false);
        }
        continue;
      }
      if (!(own && is_package_file(path_text(entry.filename())))) file_away(entry, false);
    }
  }

  bool is_package_folder(const std::string& name) const {
    for (const char* folder : {kGame, kAddOns, kUpdates, "Saves", "Screenshots", "Data"})
      if (name == lower(folder)) return true;
    return std::any_of(manifest_.files.begin(), manifest_.files.end(),
                       [&](const auto& file) { return lower(file).starts_with(name + "/"); });
  }

  bool is_package_file(const std::string& name) const {
    return std::find(manifest_.files.begin(), manifest_.files.end(), name) != manifest_.files.end();
  }

  void file_away(const fs::path& path, bool folder) {
    const auto found = recognise(path);
    if (found.kind == Kind::Other) return;
    const auto name = path_text(path.filename());
    if (found.title_id != manifest_.title_id) {
      report_("Left " + name + " where it is: it belongs to another game.");
      return;
    }
    if (found.kind == Kind::Unsupported) {
      report_("Left " + name + " where it is: a downloaded copy of the whole game cannot be used, only a disc image (.iso) or an extracted disc.");
      return;
    }
    if (!found.content_id.empty()) {
      if (const auto known = filed_.find(found.content_id); known != filed_.end() && !same_path(known->second, path)) {
        report_("Left " + name + " where it is: the same file is already in " + shown(known->second.parent_path()) + ".");
        return;
      }
    }
    const char* kind_folder = found.kind == Kind::Disc ? kGame : found.kind == Kind::AddOn ? kAddOns : kUpdates;
    auto target = folders_.root / kind_folder;
    if (found.kind != Kind::Disc) target = free_folder(target, found.display_name, path);
    fs::path destination;
    bool copied = false;
    std::string error;
    if (!move_into(path, target, destination, copied, error)) {
      report_("Could not move " + name + " to " + shown(target) + ": " + error + ".");
      return;
    }
    if (!found.content_id.empty()) filed_[found.content_id] = destination;
    report_(std::string(copied ? "Copied " : "Moved ") + (folder ? "the folder " : "") + name + " to " + shown(target) + ".");
  }

  // <parent>/<name>, or "<name> (2)" when that belongs to another add-on than
  // `file`.
  fs::path free_folder(const fs::path& parent, const std::string& display_name, const fs::path& file) const {
    const auto name = safe_file_name(display_name);
    std::error_code ec;
    for (int number = 1;; ++number) {
      const auto folder = parent / tool_support::text_path(number == 1 ? name : name + " (" + std::to_string(number) + ")");
      if (!fs::exists(folder, ec) || (fs::is_directory(folder, ec) && entries_of(folder).empty()) || same_path(folder, file))
        return folder;
    }
  }

  std::string shown(const fs::path& path) const { return path_text(path.lexically_relative(folders_.root)); }

  const package::Manifest& manifest_;
  const LibraryFolders& folders_;
  const Report& report_;
  std::map<std::string, fs::path> filed_;  // by content ID
};

struct Update {
  fs::path path;
  std::vector<std::byte> patch;
};

std::string effective_hash(const xbox::XexImage& base, const xbox::XexImage* patched = nullptr) {
  return xbox::format_effective_image_hash(xbox::compute_effective_identity(base, patched).effective_image_hash);
}

}  // namespace

void organise(const package::Manifest& manifest, const LibraryFolders& folders, const Report& report) {
  Organiser(manifest, folders, report).run();
}

bool select(const package::Manifest& manifest, const LibraryFolders& folders, const GivenFiles& given,
            Selection& selection, SelectionError& error) {
  selection = {};
  const auto supported = [&](const std::string& hash) {
    return std::find(manifest.executables.begin(), manifest.executables.end(), hash) != manifest.executables.end();
  };

  for (const auto& [id, file] : given.add_ons) {
    const auto found = recognise(file);
    if (found.kind != Kind::AddOn || found.title_id != manifest.title_id) {
      error = {id, path_text(file.filename()) + " is not an add-on for " + manifest.game + ".", false};
      return false;
    }
    selection.add_ons.push_back(file);
  }

  std::vector<fs::path> copies;
  if (given.game) {
    copies.push_back(*given.game);
  } else {
    std::error_code ec;
    for (const auto& entry : entries_of(folders.root / kGame))
      if (is_extracted_disc(entry) || (fs::is_regular_file(entry, ec) && is_disc_image(entry))) copies.push_back(entry);
  }
  if (copies.empty()) {
    error = {"game", "No copy of " + manifest.game + " was found.", true};
    return false;
  }

  // The first problem met, for when no copy works out.
  SelectionError problem;
  const auto note = [&](SelectionError found) {
    if (problem.message.empty()) problem = std::move(found);
  };

  std::vector<Update> updates;
  bool updates_read = false;
  const auto read_updates = [&] {
    if (std::exchange(updates_read, true)) return;
    auto candidates = given.update ? std::vector<fs::path>{*given.update} : files_below(folders.root / kUpdates);
    for (auto& file : candidates) {
      Update update{std::move(file), {}};
      std::string reason;
      if (filesystem::read_title_update_payload(update.path, update.patch, reason)) updates.push_back(std::move(update));
      else if (given.update) note({"update", path_text(update.path.filename()) + " is not a title update: " + reason, false});
    }
  };

  for (const auto& copy : copies) {
    const auto name = path_text(copy.filename());
    xbox::XexImage base;
    std::string reason;
    if (!read_disc(copy, base, reason)) {
      note({"game", name + " cannot be read: " + reason, false});
      continue;
    }
    if (base.title_id != manifest.title_id) {
      note({"game", name + " is another game, not " + manifest.game + ".", false});
      continue;
    }
    if (supported(effective_hash(base))) {
      selection.game = copy;
      return true;
    }
    read_updates();
    for (const auto& update : updates) {
      xbox::XexImage patched;
      if (xbox::apply_title_update(base, update.patch, patched, &reason) && supported(effective_hash(base, &patched))) {
        selection.game = copy;
        selection.update = update.path;
        return true;
      }
    }
    if (manifest.needs_title_update && updates.empty())
      note({"update", "This version of " + manifest.game + " also needs the game's title update.", true});
    else if (manifest.needs_title_update)
      note({"update", "The title update does not turn " + name + " into the version this was made for. Either the update or the disc is another release.", false});
    else
      note({"game", name + " is a different release of " + manifest.game + " than this was made for, for example from another region.", false});
  }
  error = std::move(problem);
  return false;
}

}  // namespace xenon::player
