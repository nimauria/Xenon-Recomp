#include "module_repositories.hpp"
#include "releases.hpp"
#include <algorithm>
#include <regex>
#include <set>
namespace xenon::launcher_next {
namespace {
std::string lower(std::string value) {
  for (auto &c : value)
    if (c >= 'A' && c <= 'Z')
      c += 'a' - 'A';
  return value;
}
bool valid_owner(const std::string &owner) {
  static const std::regex pattern("^[A-Za-z0-9]+(?:-[A-Za-z0-9]+)*$");
  return owner.size() <= 39 && std::regex_match(owner, pattern);
}
bool valid_name(const std::string &name) {
  static const std::regex pattern("^[A-Za-z0-9._-]{1,100}$");
  return name != "." && name != ".." && std::regex_match(name, pattern);
}
bool valid_branch(const std::string &branch) {
  static const std::regex pattern("^[A-Za-z0-9_][A-Za-z0-9._/-]{0,99}$");
  if (branch.empty())
    return true;
  return std::regex_match(branch, pattern) && branch.find("..") == std::string::npos &&
         branch.find("//") == std::string::npos && branch.back() != '/' && branch.back() != '.' &&
         !branch.ends_with(".lock");
}
Json repositories_of(const Json &state) {
  return state.contains("moduleRepositories") ? state.at("moduleRepositories")
                                              : default_repositories();
}
std::string entry_repository(const Json &entry) {
  return entry.value("repository", std::string(module_repository));
}
// Entries of enabled repositories for one identity, in repository listing order.
std::vector<const Json *> listings(const Json &state, const Json &repositories,
                                   const std::string &module_id) {
  std::vector<const Json *> result;
  if (!state.contains("catalog"))
    return result;
  for (const auto &row : repositories) {
    if (!row.value("enabled", true))
      continue;
    const auto name = row.at("repository").get<std::string>();
    for (const auto &entry : state.at("catalog").at("entries"))
      if (entry.at("id") == module_id && same_repository(entry_repository(entry), name)) {
        result.push_back(&entry);
        break;
      }
  }
  return result;
}
const Json *installed(const Json &state, const std::string &module_id) {
  if (state.contains("modules"))
    for (const auto &module : state.at("modules"))
      if (module.at("id") == module_id)
        return &module;
  return nullptr;
}
const Json *source_of(const Json &state, const std::vector<const Json *> &found,
                      const std::string &module_id) {
  const auto module = installed(state, module_id);
  if (!module)
    return found.empty() ? nullptr : found.front();
  // A module without a recorded repository was installed from a local package or folder. Only the
  // official repository may replace it; a third party never takes over an existing installation.
  const auto own = module->value("repository", std::string(module_repository));
  for (const auto entry : found)
    if (same_repository(entry_repository(*entry), own))
      return entry;
  return nullptr;
}
} // namespace
ModuleRepository official_repository() { return {module_repository, "main"}; }
bool official_repository_name(const std::string &repository) {
  return same_repository(repository, module_repository);
}
bool same_repository(const std::string &left, const std::string &right) {
  return lower(left) == lower(right);
}
ModuleRepository parse_module_repository(std::string input) {
  const auto fail = [] {
    throw std::runtime_error(
        "Enter a GitHub repository as owner/name or a github.com address, optionally with @branch");
  };
  const auto first = input.find_first_not_of(" \t\r\n");
  if (first == std::string::npos || input.size() > 300)
    fail();
  input = input.substr(first, input.find_last_not_of(" \t\r\n") - first + 1);
  ModuleRepository result;
  if (const auto at = input.find('@'); at != std::string::npos) {
    result.branch = input.substr(at + 1);
    input.erase(at);
    if (result.branch.empty() || !valid_branch(result.branch))
      fail();
  }
  const auto prefixed = [&](const std::string &value) {
    if (lower(input.substr(0, value.size())) != value)
      return false;
    input.erase(0, value.size());
    return true;
  };
  if (prefixed("https://github.com/") || prefixed("https://www.github.com/") ||
      prefixed("github.com/") || prefixed("www.github.com/")) {
    if (!input.empty() && input.back() == '/')
      input.pop_back();
    if (lower(input).ends_with(".git"))
      input.erase(input.size() - 4);
  }
  const auto slash = input.find('/');
  if (slash == std::string::npos || input.find('/', slash + 1) != std::string::npos)
    fail();
  if (!valid_owner(input.substr(0, slash)) || !valid_name(input.substr(slash + 1)))
    fail();
  result.repository = input;
  if (official_repository_name(input) && result.branch.empty())
    result.branch = official_repository().branch;
  return result;
}
std::string repository_base(const std::string &repository, const std::string &branch) {
  const auto checked = parse_module_repository(repository);
  if (checked.repository != repository || !valid_branch(branch))
    throw std::runtime_error("Invalid module repository");
  return "https://raw.githubusercontent.com/" + repository + "/" +
         (branch.empty() ? "HEAD" : branch) + "/";
}
Json default_repositories() {
  return Json::array({{{"repository", module_repository},
                       {"branch", official_repository().branch},
                       {"enabled", true},
                       {"official", true}}});
}
void validate_repositories(const Json &repositories) {
  if (!repositories.is_array() || repositories.empty() ||
      repositories.size() > maximum_user_repositories + 1)
    throw std::runtime_error("Invalid module repository list");
  std::set<std::string> seen;
  for (const auto &row : repositories) {
    const auto name = row.at("repository").get<std::string>();
    if (parse_module_repository(name).repository != name ||
        !valid_branch(row.value("branch", "")) || !row.at("enabled").is_boolean() ||
        row.value("official", false) != official_repository_name(name) ||
        !seen.insert(lower(name)).second)
      throw std::runtime_error("Invalid module repository record");
  }
  if (!official_repository_name(repositories.front().at("repository")))
    throw std::runtime_error("The official module repository must be listed first");
}
Json &find_repository(Json &repositories, const std::string &repository) {
  for (auto &row : repositories)
    if (same_repository(row.at("repository").get<std::string>(), repository))
      return row;
  throw std::runtime_error("That module repository is not listed");
}
const Json *module_source_entry(const Json &state, const std::string &module_id) {
  return source_of(state, listings(state, repositories_of(state), module_id), module_id);
}
Json effective_catalog_entries(const Json &state) {
  Json result = Json::array();
  if (!state.contains("catalog"))
    return result;
  const auto repositories = repositories_of(state);
  std::set<std::string> done;
  for (const auto &row : state.at("catalog").at("entries")) {
    const auto id = row.at("id").get<std::string>();
    if (!done.insert(id).second)
      continue;
    const auto found = listings(state, repositories, id);
    if (found.empty())
      continue;
    const auto source = source_of(state, found, id);
    auto entry = source ? *source : *found.front();
    const auto own = entry_repository(entry);
    entry["official"] = official_repository_name(own);
    entry["updatesBlocked"] = source == nullptr;
    entry["conflicts"] = Json::array();
    for (const auto other : found)
      if (!same_repository(entry_repository(*other), own))
        entry["conflicts"].push_back(entry_repository(*other));
    result.push_back(std::move(entry));
  }
  return result;
}
} // namespace xenon::launcher_next
