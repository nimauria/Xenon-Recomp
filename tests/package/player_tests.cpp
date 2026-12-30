// What the player does with someone's own files (xenon_player/library.hpp).

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#include "test_game.hpp"
#include "xenon_player/player.hpp"

using namespace xenon::player;
using namespace xenon::test::game;
using xenon::package::Manifest;

namespace {

constexpr std::byte kRelease{0x11};
constexpr std::byte kOtherRelease{0x22};
constexpr std::byte kUpdated{0x33};

Manifest make_manifest(std::vector<std::string> executables, bool needs_update = false) {
  Manifest manifest;
  manifest.name = "Test Flight at 120 fps";
  manifest.package_version = "1.0.0";
  manifest.game = "Test Flight";
  manifest.title_id = kTitleId;
  manifest.executables = std::move(executables);
  manifest.needs_title_update = needs_update;
  manifest.module_id = "org.test.flight";
  manifest.files = {"Play.exe", "runtime/xenon_runtime_host.exe", "module/xenon-module.json"};
  return manifest;
}

struct Folder {
  fs::path root;
  explicit Folder(const char* name) : root(fs::temp_directory_path() / "xenon_player_tests" / name) {
    fs::remove_all(root);
    fs::create_directories(root);
  }
  ~Folder() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

bool mentions(const std::vector<std::string>& lines, std::string_view text) {
  return std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.find(text) != std::string::npos; });
}

void test_organise() {
  const Folder folder("organise");
  const auto& root = folder.root;
  const auto executable = make_executable(kRelease);
  const auto manifest = make_manifest({hash_of(executable)});
  const auto disc = make_disc(executable);
  const auto first = make_add_on("Ace: Missions 01/02?", 1);
  const auto second = make_add_on("Same Name", 2);
  const auto third = make_add_on("Same Name", 3);
  write(root / "My Game (USA).iso", disc);
  // As downloaded: no extension and a name nobody can read.
  write(root / "4F1C0A", first);
  write(root / "4F1C0B", second);
  write(root / "4F1C0C", third);
  write(root / "4F1C0A copy", first);
  write(root / "another game.bin", make_add_on("Elsewhere", 9, kOtherTitleId));
  write(root / "tu", xenon::test::make_test_title_update_stfs(kTitleId, kMediaId, make_update_patch(kUpdated)));
  write_text(root / "Play.exe", "the player");
  write_text(root / "notes.txt", "mine");
  // As it is on a console's drive, and unzipped into a folder of its own.
  write(root / "4D530001/00000002/ABCDEF", make_add_on("From A Console", 4));
  write(root / "unzipped/deep/file", make_add_on("Unzipped", 5));

  std::vector<std::string> lines;
  const LibraryFolders folders{root, {root}};
  const auto report = [&](const std::string& line) { lines.push_back(line); };
  organise(manifest, folders, report);
  assert(fs::file_size(root / "Game/My Game (USA).iso") == disc.size());
  assert(fs::is_regular_file(root / "DLC/Ace Missions 01 02/4F1C0A"));
  assert(fs::is_regular_file(root / "DLC/Same Name/4F1C0B"));
  assert(fs::is_regular_file(root / "DLC/Same Name (2)/4F1C0C"));
  assert(fs::is_regular_file(root / "DLC/From A Console/ABCDEF"));
  assert(fs::is_regular_file(root / "DLC/Unzipped/file"));
  assert(fs::is_regular_file(root / "Updates/Title Update/tu"));
  // Moved, not copied.
  assert(!fs::exists(root / "My Game (USA).iso") && !fs::exists(root / "4F1C0A"));
  // A second copy, another game's file and everything else stay.
  assert(fs::is_regular_file(root / "4F1C0A copy") && mentions(lines, "Left 4F1C0A copy"));
  assert(fs::is_regular_file(root / "another game.bin") && mentions(lines, "another game"));
  assert(read_text(root / "notes.txt") == "mine" && read_text(root / "Play.exe") == "the player");

  // Nothing is left to do, and a file dropped later is still picked up,
  // also straight into DLC.
  lines.clear();
  organise(manifest, folders, report);
  assert(!mentions(lines, "Moved"));
  write(root / "DLC/late", make_add_on("Late", 6));
  organise(manifest, folders, report);
  assert(fs::is_regular_file(root / "DLC/Late/late"));

  // An existing file is never replaced.
  write(root / "My Game (USA).iso", make_disc(make_executable(kOtherRelease)));
  lines.clear();
  organise(manifest, folders, report);
  assert(read_text(root / "Game/My Game (USA).iso").size() == disc.size());
  assert(fs::is_regular_file(root / "My Game (USA).iso") && mentions(lines, "already exists"));
}

// Beside a single-program package lies a downloads folder, with other
// people's folders in it.
void test_foreign_folder() {
  const Folder folder("downloads");
  const auto executable = make_executable(kRelease);
  const auto manifest = make_manifest({hash_of(executable)});
  const auto root = folder.root / "Test Flight at 120 fps";
  fs::create_directories(root);
  write(folder.root / "game.iso", make_disc(executable));
  write(folder.root / "DLC/add-on", make_add_on("Beside", 1));
  write(folder.root / "emulator/content/add-on", make_add_on("Not Ours To Move", 2));
  organise(manifest, {root, {root, folder.root}}, [](const std::string&) {});
  assert(fs::is_regular_file(root / "Game/game.iso"));
  assert(fs::is_regular_file(root / "DLC/Beside/add-on"));
  assert(fs::is_regular_file(folder.root / "emulator/content/add-on"));
}

void test_extracted_disc() {
  const Folder folder("extracted");
  const auto executable = make_executable(kRelease);
  const auto manifest = make_manifest({hash_of(executable)});
  write(folder.root / "dump/Default.xex", executable);
  write_text(folder.root / "dump/Data/plane.bin", "plane");
  const LibraryFolders folders{folder.root, {folder.root}};
  organise(manifest, folders, [](const std::string&) {});
  assert(fs::is_regular_file(folder.root / "Game/dump/Data/plane.bin") && !fs::exists(folder.root / "dump"));
  Selection selection;
  SelectionError error;
  assert(select(manifest, folders, {}, selection, error));
  assert(selection.game == folder.root / "Game/dump" && !selection.update);
}

void test_select() {
  const Folder folder("select");
  const auto& root = folder.root;
  const LibraryFolders folders{root, {root}};
  const auto executable = make_executable(kRelease);
  const auto patch = make_update_patch(kUpdated);
  const auto plain = make_manifest({hash_of(executable)});
  const auto updated = make_manifest({hash_of(executable, &patch)}, true);
  Selection selection;
  SelectionError error;

  assert(!select(plain, folders, {}, selection, error) && error.input == "game" && error.missing);

  // The wrong release alone is refused; beside the right one it is passed over.
  write(root / "Game/a.iso", make_disc(make_executable(kOtherRelease)));
  assert(!select(plain, folders, {}, selection, error));
  assert(error.input == "game" && !error.missing && error.message.find("different release") != std::string::npos);
  write(root / "Game/b.iso", make_disc(executable));
  assert(select(plain, folders, {}, selection, error) && selection.game == root / "Game/b.iso");

  // A module made for the updated game needs the update, and gets it.
  assert(!select(updated, folders, {}, selection, error) && error.input == "update" && error.missing);
  const auto update = write(root / "Updates/Title Update/tu", xenon::test::make_test_title_update_stfs(kTitleId, kMediaId, patch));
  assert(select(updated, folders, {}, selection, error) && selection.update == update);
  // This update replaces the whole executable, so it makes the other release
  // the same program: what runs decides, not the disc it came from.
  assert(selection.game == root / "Game/a.iso");
  fs::remove(root / "Game/a.iso");
  assert(select(updated, folders, {}, selection, error) && selection.game == root / "Game/b.iso");
  // An update whose result is not what the module was made from is refused.
  const auto other_patch = make_update_patch(kOtherRelease);
  assert(!select(make_manifest({hash_of(executable, &other_patch)}, true), folders, {}, selection, error));
  assert(error.input == "update" && !error.missing && error.message.find("another release") != std::string::npos);
  // One made for the plain disc ignores it: applying it would change the code.
  assert(select(plain, folders, {}, selection, error) && !selection.update);

  // Files named by a launcher are used where they are, and checked.
  const Folder elsewhere("elsewhere");
  GivenFiles given;
  given.game = write(elsewhere.root / "copy.iso", make_disc(executable));
  given.add_ons.emplace_back("dlc1", write(elsewhere.root / "one", make_add_on("One", 1)));
  assert(select(plain, folders, given, selection, error));
  assert(selection.game == *given.game && selection.add_ons.size() == 1 && fs::exists(*given.game));
  given.add_ons.emplace_back("dlc2", write(elsewhere.root / "two", make_add_on("Two", 2, kOtherTitleId)));
  assert(!select(plain, folders, given, selection, error) && error.input == "dlc2");
  given.add_ons.clear();
  given.game = write(elsewhere.root / "other.iso", make_disc(make_executable(kRelease, kOtherTitleId)));
  assert(!select(plain, folders, given, selection, error) && error.message.find("another game") != std::string::npos);
  given.game = write_text(elsewhere.root / "broken.iso", "not a disc");
  assert(!select(plain, folders, given, selection, error) && error.message.find("cannot be read") != std::string::npos);
  given.game = root / "Game/b.iso";
  given.update = write_text(elsewhere.root / "tu", "not an update");
  assert(!select(updated, folders, given, selection, error) && error.input == "update");
}

void test_options() {
  Options options;
  std::string error;
  assert(parse_options({"--game=C:/a b.iso", "--dlc1=one", "--dlc12=two", "--prepare"}, options, error));
  assert(options.prepare && options.given.game && options.given.add_ons.size() == 2);
  assert(options.given.add_ons[1].first == "dlc12" && options.given.add_ons[1].second.is_absolute());
  for (const char* bad : {"--game", "--game=", "--dlcx=1", "--dlc=1", "game.iso", "--prepare=1"})
    assert(!parse_options({bad}, options, error) && !error.empty());
}

void test_launch_configuration() {
  auto manifest = make_manifest({std::string(40, 'a')});
  manifest.native_extension = "module/xenon_game_module.dll";
  auto settings = xenon::core::JsonValue::make_object();
  settings.set("launch", xenon::core::JsonValue(xenon::core::JsonValue::Object{{"renderer", "D3D12"}}));
  apply_settings(manifest, settings);
  const Session session{manifest, fs::path("root"), fs::path("data")};
  const auto launch = launch_configuration(session, {"disc.iso", fs::path("tu"), {"one", "two"}});
  assert(launch.get_string("renderer") == "D3D12" && launch.get_string("contentPath") == "disc.iso");
  assert(launch.get_string("titleUpdatePath") == "tu" && launch.get("dlc").as_array()->size() == 2);
  assert(launch.get_string("gameId") == "4D530001");
}

}  // namespace

int main() {
  test_organise();
  test_foreign_folder();
  test_extracted_disc();
  test_select();
  test_options();
  test_launch_configuration();
  std::cout << "Player tests passed\n";
  return 0;
}
