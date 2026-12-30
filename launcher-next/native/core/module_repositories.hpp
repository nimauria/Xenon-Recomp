#pragma once
#include "state_file.hpp"
#include <string>
#include <vector>
namespace xenon::launcher_next {
// A GitHub repository that publishes modules. The official repository is always listed: it can be
// disabled but never removed, and it wins every identity conflict.
struct ModuleRepository {
  std::string repository; // "owner/name", spelled as the user or the project wrote it
  std::string branch;     // empty selects the repository's default branch
};
inline constexpr std::size_t maximum_user_repositories = 16;
ModuleRepository official_repository();
bool official_repository_name(const std::string &repository);
// GitHub names are case-insensitive.
bool same_repository(const std::string &left, const std::string &right);
// Accepts "owner/name" or a github.com URL, each with an optional "@branch". Throws otherwise.
ModuleRepository parse_module_repository(std::string input);
// Raw-file base URL, ending in '/'. The host is fixed; only validated names are interpolated.
std::string repository_base(const std::string &repository, const std::string &branch);
Json default_repositories();
void validate_repositories(const Json &repositories);
Json &find_repository(Json &repositories, const std::string &repository);
// Stored catalogue entries hold every repository's listing. These resolve one identity.
// The entry an update or install of this module may come from: the installed module's own
// repository, the official repository for a locally installed one, otherwise the first listing.
const Json *module_source_entry(const Json &state, const std::string &module_id);
// One entry per identity for presentation, with the other publishers named in "conflicts".
Json effective_catalog_entries(const Json &state);
} // namespace xenon::launcher_next
