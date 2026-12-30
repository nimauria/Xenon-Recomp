// Building, checking and using a packaged game (tools/xenon_package,
// tools/xenon_player), up to a stand-in game being started by the real
// programs.

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "test_game.hpp"
#include "xenon_package/archive.hpp"
#include "xenon_package/binaries.hpp"
#include "xenon_package/builder.hpp"

using namespace xenon::package;
using namespace xenon::test::game;
using xenon::core::JsonValue;
using xenon::tool_support::path_text;

namespace {

constexpr std::byte kRelease{0x11};

void set_variable(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

template <typename Error>
bool throws(const std::function<void()>& action, std::string_view text = {}) {
  try {
    action();
  } catch (const Error& error) {
    if (std::string_view(error.what()).find(text) != std::string_view::npos) return true;
    std::cerr << "unexpected message: " << error.what() << "\n";
  }
  return false;
}

int run_command(const std::string& command) {
#if defined(_WIN32)
  return std::system(("\"" + command + "\"").c_str());
#else
  const int status = std::system(command.c_str());
  return status < 0 ? status : WEXITSTATUS(status);
#endif
}

std::string quote(const fs::path& path) { return "\"" + path_text(path) + "\""; }

JsonValue read_json(const fs::path& file) {
  JsonValue value;
  const bool parsed = JsonValue::parse(read_text(file), value);
  assert(parsed);
  static_cast<void>(parsed);
  return value;
}

void test_names() {
  assert(safe_file_name("Ace Combat 6: Fires of Liberation") == "Ace Combat 6 Fires of Liberation");
  assert(safe_file_name("  a/b\\c?*  ") == "a b c");
  assert(safe_file_name("CON") == "_CON" && safe_file_name("com1.txt") == "_com1.txt" && safe_file_name("Console") == "Console");
  assert(safe_file_name("...") == "Untitled" && safe_file_name("v1.") == "v1");
  // Cut between characters: 27 of three bytes do not fit into 80.
  std::string long_name;
  for (int i = 0; i < 40; ++i) long_name += "\xe6\x97\xa5";
  assert(safe_file_name(long_name).size() == 78);
  for (const char* good : {"a", "module/x.dll", "Game Name.exe", "a/b/c"}) assert(is_safe_entry_name(good));
  for (const char* bad : {"", "/a", "a/", "a//b", "../a", "a/../b", "a\\b", "C:/a", "a.", "a /b", "a\nb"}) assert(!is_safe_entry_name(bad));
  for (const char* good : {"1.2.0", "0.0.1-beta.2"}) assert(is_version(good));
  for (const char* bad : {"", "1", "1.2", "1.2.3.4", "v1.2.0", "1.2.0-", "1..2", "1.2."}) assert(!is_version(bad));
}

void test_archive(const fs::path& root) {
  const auto file = root / "archive.zip";
  std::string large;
  for (int i = 0; i < 300000; ++i) large += static_cast<char>((i * 7919) >> 5);
  const auto source = write_text(root / "large.bin", large);
  write_text(root / "empty", "");
  // Appended to something else, as in a single-program package.
  write_text(file, "a program");
  {
    ArchiveWriter writer(file);
    writer.add_file("folder/large.bin", source);
    writer.add_file("empty", root / "empty");
    writer.add_text("text.txt", "hello");
    assert(throws<ArchiveError>([&] { writer.add_text("../out", "x"); }));
    writer.finish();
    append_trailer(file, {writer.start(), writer.size()});
  }
  AppendedArchive found;
  assert(find_appended_archive(file, found) && found.start == 9);
  {
    const ArchiveReader reader(file, found.start, found.size);
    assert(reader.entries().size() == 3 && reader.contains("empty") && reader.read_text("text.txt") == "hello");
    assert(reader.read_start("folder/large.bin", 4) == large.substr(0, 4));
    assert(throws<ArchiveError>([&] { (void)reader.read_text("folder/large.bin", 10); }));
    reader.extract("folder/large.bin", root / "out.bin");
    assert(read_text(root / "out.bin") == large);
  }
  assert(!find_appended_archive(source, found));

  // A damaged byte is found by the entry's CRC, a cut file by the trailer.
  auto bytes = read_text(file);
  bytes[9 + 200] = static_cast<char>(~bytes[9 + 200]);
  write_text(root / "damaged", bytes);
  assert(find_appended_archive(root / "damaged", found));
  const ArchiveReader damaged(root / "damaged", found.start, found.size);
  assert(throws<ArchiveError>([&] { damaged.extract("folder/large.bin", root / "out.bin"); }));
  write_text(root / "cut", read_text(file).erase(100, 50));
  assert(throws<ArchiveError>([&] { (void)find_appended_archive(root / "cut", found); }, "damaged"));
}

struct Fixture {
  fs::path root;
  BuildOptions options;
  std::vector<std::byte> executable = make_executable(kRelease);
  std::vector<std::byte> patch = make_update_patch(std::byte{0x33});

  explicit Fixture(fs::path folder) : root(std::move(folder)) {
    const fs::path host = XENON_FAKE_HOST_PATH;
    const auto module = root / "module source";
    write_text(module / "xenon-module.json",
               R"({"schema":"xenon.game-module","id":"org.test.flight","name":"Project Flight","version":"0.3.0","gameIds":["4D530001"]})");
    write_text(module / "entry.json", R"({"game":{"title":"Test Flight"}})");
    write_text(module / "LICENSE", "module license");
    // A working folder also holds what must not leave the maker's PC.
    write(module / "game-data/default.xex", executable);
    write_text(module / "session/log.txt", "private");
    for (const auto* applied : {&executable, static_cast<std::vector<std::byte>*>(nullptr)}) {
      const auto hash = applied ? hash_of(executable) : hash_of(executable, &patch);
      write_text(module / "xenon-analysis/revisions" / hash / "analysis.json",
                 std::string(R"({"identity":{"titleUpdateApplied":)") + (applied ? "false" : "true") + "}}");
    }
    write_text(module / "xenon-analysis/manifest.json", "{}");
    write_text(root / "licenses/LICENSE", "license");
    options.module_folder = module;
    options.native_extension = XENON_FAKE_MODULE_PATH;
    options.runtime_folder = host.parent_path();
    options.player = XENON_PLAYER_PATH;
    options.licenses = root / "licenses";
    options.redistributables = installed_redistributables();
    options.name = "Test Flight: 120 fps";
    options.package_version = "1.0.0";
    options.repository = "someone/test-flight";
    options.notes = "Runs at 120 fps.";
    options.output = root / "out/package.zip";
    set_variable("XENON_TEST_REVISIONS", hash_of(executable));
  }
};

bool holds(const Manifest& manifest, std::string_view file) {
  return std::find(manifest.files.begin(), manifest.files.end(), file) != manifest.files.end();
}

void test_build(const fs::path& root) {
  Fixture fixture(root);
  auto& options = fixture.options;
  JsonValue settings;
  assert(JsonValue::parse(R"({"launch":{"renderer":"D3D12","displayResolution":"1920x1080"},"env":{"GAME_FRAME_RATE":"120"}})", settings));
  options.settings = settings;
  const auto built = build_package(options);
  const auto& manifest = built.manifest;
  assert(manifest.game == "Test Flight" && manifest.title_id == kTitleId && !manifest.needs_title_update);
  assert(manifest.executables == std::vector<std::string>{hash_of(fixture.executable)});
  assert(holds(manifest, "module/xenon-analysis/manifest.json") && holds(manifest, "licenses/LICENSE"));
  assert(holds(manifest, "licenses/module/LICENSE") && holds(manifest, "recomplauncher.json"));
  for (const auto& file : manifest.files)
    assert(file.find("game-data") == std::string::npos && file.find("session") == std::string::npos);
#if defined(_MSC_VER) && !defined(_DEBUG)
  // The host is built like the real one; a PC without Visual C++ needs these.
  assert(holds(manifest, "runtime/vcruntime140.dll") && holds(manifest, "runtime/msvcp140.dll"));
  assert(!holds(manifest, "runtime/kernel32.dll"));
#endif
  const auto verified = verify_package(options.output);
  assert(verified.format == Format::Zip && verified.manifest.launch.get_string("renderer") == "D3D12");
  assert(verified.manifest.environment.at("GAME_FRAME_RATE") == "120");

  assert(throws<BuildError>([&] { (void)build_package(options); }, "already exists"));
  options.overwrite = true;
  (void)build_package(options);

  // Whether the title update is needed comes from the module.
  set_variable("XENON_TEST_REVISIONS", hash_of(fixture.executable, &fixture.patch));
  const auto updated = build_package(options).manifest;
  assert(updated.needs_title_update);
  assert(recomplauncher_manifest(updated).dump().find("--update={input:update}") != std::string::npos);
  assert(recomplauncher_manifest(manifest).dump().find("--update") == std::string::npos);
  set_variable("XENON_TEST_REVISIONS", "");
  assert(throws<BinaryError>([&] { (void)build_package(options); }, "not a prepared game module"));
  set_variable("XENON_TEST_REVISIONS", hash_of(fixture.executable));

  // The player's own decisions and PC are not the package's to set.
  for (const char* bad : {R"({"launch":{"contentPath":"C:/"}})", R"({"env":{"PATH":"C:/"}})", R"({"env":{"a b":"1"}})",
                          R"({"other":{}})", R"({"env":{"X":1}})", "[]"}) {
    JsonValue refused;
    assert(JsonValue::parse(bad, refused));
    Manifest target;
    assert(throws<ManifestError>([&] { apply_settings(target, refused); }));
  }
}

// Game content is refused whatever it is called and wherever it was put, and
// nothing is left behind.
void test_content_guard(const fs::path& root) {
  Fixture fixture(root);
  auto& options = fixture.options;
  const auto disc = make_disc(fixture.executable);
  const std::vector<std::pair<const char*, std::vector<std::byte>>> kContent{
      {"disc", disc}, {"executable", fixture.executable}, {"add-on", make_add_on("Add-on", 1)}};
  for (const auto& [name, bytes] : kContent) {
    const auto hidden = write(options.module_folder / "xenon-analysis/notes.txt", bytes);
    assert(is_game_content(hidden));
    assert(throws<GameContentError>([&] { (void)build_package(options); }, "game content"));
    assert(!fs::exists(options.output) && !fs::exists(path_text(options.output) + ".partial"));
    fs::remove(hidden);
  }
  // A package someone else changed afterwards does not pass either.
  const auto manifest = build_package(options).manifest;
  const auto altered = root / "altered.zip";
  {
    ArchiveWriter writer(altered);
    auto changed = manifest;
    changed.files.push_back("extra.bin");
    writer.add_file("extra.bin", write(root / "extra", disc));
    for (const auto& file : manifest.files) writer.add_text(file, file == kManifestFile ? to_json(changed).dump() : "x");
    writer.finish();
  }
  assert(throws<GameContentError>([&] { (void)verify_package(altered); }));
}

std::string package_command(const Fixture& fixture, const fs::path& output, const std::string& version) {
  const auto& options = fixture.options;
  return quote(XENON_PACKAGE_PATH) + " --module " + quote(options.module_folder) + " --native-extension " +
         quote(options.native_extension) + " --name \"Test Flight\" --package-version " + version + " --output " +
         quote(output) + " --runtime-dir " + quote(options.runtime_folder) + " --licenses " + quote(options.licenses) +
         " --json";
}

void test_command_line(const fs::path& root) {
  const Fixture fixture(root);
  const auto zip = root / "flight.zip";
  assert(run_command(package_command(fixture, zip, "1.0.0") + " > " + quote(root / "result.json")) == 0);
  const auto result = read_json(root / "result.json");
  assert(result.get_bool("ok") && result.get_string("titleId") == "4D530001");
  assert(run_command(quote(XENON_PACKAGE_PATH) + " --verify " + quote(zip) + " --json > " + quote(root / "result.json")) == 0);
  assert(read_json(root / "result.json").get_string("format") == "zip");
  const std::string silent = " > " + quote(root / "out.txt") + " 2>&1";
  assert(run_command(quote(XENON_PACKAGE_PATH) + " --name x" + silent) == 1);
  assert(run_command(package_command(fixture, zip, "1.0.0") + silent) == 2);  // exists
  assert(run_command(package_command(fixture, root / "b.zip", "one") + silent) == 2);
  write_text(root / "bad.zip", "not a package");
  assert(run_command(quote(XENON_PACKAGE_PATH) + " --verify " + quote(root / "bad.zip") + silent) == 2);
  write(fixture.options.module_folder / "xenon-analysis/x", fixture.executable);
  assert(run_command(package_command(fixture, root / "c.zip", "1.0.0") + silent) == 3);
  assert(!fs::exists(root / "c.zip"));
}

void unpack(const fs::path& zip, const fs::path& folder) {
  const ArchiveReader archive(zip);
  for (const auto& entry : archive.entries()) {
    const auto file = folder / xenon::tool_support::text_path(entry.name);
    fs::create_directories(file.parent_path());
    archive.extract(entry.name, file);
#if !defined(_WIN32)
    fs::permissions(file, fs::perms::owner_all);
#endif
  }
}

// What someone who downloaded the package does, with the real programs.
void test_play(const fs::path& root) {
  Fixture fixture(root);
  auto& options = fixture.options;
  JsonValue settings;
  assert(JsonValue::parse(R"({"env":{"GAME_FRAME_RATE":"120"}})", settings));
  options.settings = settings;
  const auto manifest = build_package(options).manifest;
  const auto folder = root / xenon::tool_support::text_path("caf\xc3\xa9 & games");
  unpack(options.output, folder);
  const auto play = quote(folder / xenon::tool_support::text_path(manifest.player));
  const auto output = root / "out.txt";
  const auto silent = " > " + quote(output) + " 2>&1";
  set_variable("XENON_TEST_OUTCOME", "");

  // As RecompLauncher asks: nothing there yet, the wrong game, the right one.
  assert(run_command(play + " --prepare" + silent) == 2);
  assert(read_text(output).find("wrong-input game ") != std::string::npos);
  const auto disc = write(root / "elsewhere/my disc.iso", make_disc(fixture.executable));
  const auto add_on = write(root / "elsewhere/add-on", make_add_on("Add-on", 1));
  const auto data = root / "launcher data";
  const auto given = " \"--data=" + path_text(data) + "\" \"--game=" + path_text(disc) + "\" \"--dlc1=" + path_text(add_on) + "\"";
  assert(run_command(play + " --prepare" + given + silent) == 0);
  assert(read_text(output).find("progress 1 ") != std::string::npos);
  assert(run_command(play + given + silent) == 0);
  auto seen = read_json(data / "Data/seen.json");
  assert(fs::equivalent(xenon::tool_support::text_path(seen.get("launch").get_string("contentPath")), disc));
  assert(seen.get("launch").get("dlc").as_array()->size() == 1);
  assert(seen.get_string("frameRate") == "120");
  assert(fs::is_directory(data / "Saves") && fs::is_regular_file(disc));

  // On its own: files dropped into the folder are sorted, then it plays.
  write(folder / "my disc.iso", make_disc(fixture.executable));
  write(folder / "0A1B2C", make_add_on("Extra Missions", 2));
  assert(run_command(play + silent) == 0);
  assert(fs::is_regular_file(folder / "Game/my disc.iso") && fs::is_regular_file(folder / "DLC/Extra Missions/0A1B2C"));
  seen = read_json(folder / "Data/seen.json");
  assert(fs::equivalent(xenon::tool_support::text_path(seen.get("launch").get_string("dlcRootPath")), folder / "DLC"));
  // A variable someone set for themselves counts over the package's.
  set_variable("GAME_FRAME_RATE", "60");
  assert(run_command(play + silent) == 0);
  assert(read_json(folder / "Data/seen.json").get_string("frameRate") == "60");
  set_variable("GAME_FRAME_RATE", "");
}

#if defined(_WIN32)
void test_single_program(const fs::path& root) {
  Fixture fixture(root);
  set_variable("XENON_TEST_OUTCOME", "");
  const auto downloads = root / "downloads";
  const auto program = downloads / "setup.exe";
  const auto silent = " > " + quote(root / "out.txt") + " 2>&1";
  assert(run_command(package_command(fixture, program, "1.0.0") + silent) == 0);
  assert(verify_package(program).format == Format::Program);
  write(downloads / "my disc.iso", make_disc(fixture.executable));
  write_text(downloads / "letter.txt", "mine");

  assert(run_command(quote(program) + silent) == 0);
  const auto folder = downloads / "Test Flight";
  assert(fs::is_regular_file(folder / "Test Flight.exe") && fs::is_regular_file(folder / "Game/my disc.iso"));
  assert(fs::is_regular_file(folder / "Data/seen.json") && read_text(downloads / "letter.txt") == "mine");
  const auto host = folder / "runtime" / fs::path(XENON_FAKE_HOST_PATH).filename();
  const auto installed = fs::last_write_time(host);

  // Again: nothing is unpacked twice.
  write_text(folder / "Saves/slot1", "progress");
  assert(run_command(quote(program) + silent) == 0);
  assert(fs::last_write_time(host) == installed);

  // A new version replaces the package's files and leaves everyone else's.
  write_text(fixture.options.module_folder / "xenon-analysis/new.json", "{}");
  fs::remove(fixture.options.module_folder / "xenon-analysis/manifest.json");
  const auto newer = downloads / "setup 2.exe";
  assert(run_command(package_command(fixture, newer, "1.1.0") + silent) == 0);
  assert(run_command(quote(newer) + silent) == 0);
  assert(load_manifest(folder / kManifestFile).package_version == "1.1.0");
  assert(fs::exists(folder / "module/xenon-analysis/new.json") && !fs::exists(folder / "module/xenon-analysis/manifest.json"));
  assert(read_text(folder / "Saves/slot1") == "progress" && fs::exists(folder / "Game/my disc.iso"));
  assert(!fs::exists(folder / ".unpacking"));

  // A folder that is not its own is left alone.
  const auto other = root / "other";
  fs::create_directories(other / "Test Flight");
  fs::copy_file(program, other / "setup.exe");
  write_text(other / "Test Flight/thesis.txt", "mine");
  assert(run_command(quote(other / "setup.exe") + " --organise" + silent) == 1);
  assert(!fs::exists(other / "Test Flight/runtime") && read_text(other / "Test Flight/thesis.txt") == "mine");
}
#endif

}  // namespace

int main() {
  const auto root = fs::temp_directory_path() / "xenon_package_tests";
  fs::remove_all(root);
  fs::create_directories(root);
  test_names();
  test_archive(root / "archive");
  test_build(root / "build");
  test_content_guard(root / "guard");
  test_command_line(root / "command line");
  test_play(root / "play");
#if defined(_WIN32)
  test_single_program(root / "single");
#endif
  fs::remove_all(root);
  std::cout << "Package tests passed\n";
  return 0;
}
