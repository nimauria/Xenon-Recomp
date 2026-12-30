#pragma once
#include "state_file.hpp"
namespace xenon::launcher_next {
inline constexpr std::size_t maximum_multiplayer_peers = 16;
Json default_multiplayer();
bool valid_ipv4(const std::string &value);
bool valid_peer(const std::string &value);
// Returns the stored form of a multiplayer choice, or throws with a user-facing reason.
Json normalize_multiplayer(const Json &value, const std::string &service_url);
// The "multiplayer" block of the runtime launch configuration.
Json multiplayer_configuration(const Json &state);
void validate_service_url(const std::string &url, const std::string &environment);
} // namespace xenon::launcher_next
