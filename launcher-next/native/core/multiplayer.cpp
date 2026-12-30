#include "multiplayer.hpp"
#include <algorithm>
#include <regex>
#include <set>
namespace xenon::launcher_next {
Json default_multiplayer() {
  return {{"mode", "offline"}, {"peers", Json::array()}, {"adapterAddress", ""},
          {"displayName", ""}};
}
bool valid_ipv4(const std::string &value) {
  static const std::regex octets(
      "^(?:(?:25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\\.){3}"
      "(?:25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])$");
  return value.size() <= 15 && std::regex_match(value, octets);
}
bool valid_peer(const std::string &value) {
  if (valid_ipv4(value))
    return true;
  static const std::regex host("^[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"
                               "(?:\\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*$");
  if (value.empty() || value.size() > 253 || !std::regex_match(value, host))
    return false;
  // A numeric final label is a malformed address, not a host name.
  const auto last = value.substr(value.find_last_of('.') + 1);
  return last.find_first_not_of("0123456789") != std::string::npos;
}
void validate_service_url(const std::string &url, const std::string &environment) {
  if (environment != "Offline" && environment != "Development" && environment != "Production")
    throw std::runtime_error("Unknown service environment");
  if (url.empty())
    return;
  static const std::regex secure("^https://[A-Za-z0-9.-]+(?::[0-9]{1,5})?(?:/[A-Za-z0-9._~/-]*)?$");
  static const std::regex local(
      "^http://(?:localhost|127\\.0\\.0\\.1)(?::[0-9]{1,5})?(?:/[A-Za-z0-9._~/-]*)?$");
  if (url.size() > 2048 || (!std::regex_match(url, secure) &&
                            !(environment == "Development" && std::regex_match(url, local))))
    throw std::runtime_error("Use an https:// service address, or a localhost address in the "
                             "Development environment");
}
Json normalize_multiplayer(const Json &value, const std::string &service_url) {
  auto result = default_multiplayer();
  const auto mode = value.value("mode", std::string("offline"));
  if (mode != "offline" && mode != "systemLink" && mode != "xenonNetwork")
    throw std::runtime_error("Unknown multiplayer mode");
  if (mode == "xenonNetwork" && service_url.empty())
    throw std::runtime_error("Xenon Network is not available until a service address is set");
  result["mode"] = mode;
  const auto peers = value.value("peers", Json::array());
  if (!peers.is_array() || peers.size() > maximum_multiplayer_peers)
    throw std::runtime_error("Use at most 16 direct peers");
  std::set<std::string> seen;
  for (const auto &peer : peers) {
    const auto text = peer.get<std::string>();
    if (!valid_peer(text))
      throw std::runtime_error("Each peer must be an IPv4 address or a host name");
    if (seen.insert(text).second)
      result["peers"].push_back(text);
  }
  const auto adapter = value.value("adapterAddress", std::string());
  if (!adapter.empty() && !valid_ipv4(adapter))
    throw std::runtime_error("The adapter address must be an IPv4 address or left automatic");
  result["adapterAddress"] = adapter;
  const auto name = value.value("displayName", std::string());
  if (name.size() > 64 ||
      std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || c == 0x7F; }))
    throw std::runtime_error("Use a display name of at most 64 bytes without control characters");
  result["displayName"] = name;
  return result;
}
Json multiplayer_configuration(const Json &state) {
  const auto settings = state.value("settings", Json::object());
  const auto url = settings.value("network/baseUrl", std::string());
  const auto environment = settings.value("network/environment", std::string("Offline"));
  validate_service_url(url, environment);
  auto result = normalize_multiplayer(state.value("multiplayer", default_multiplayer()), url);
  result["service"] = {{"baseUrl", url}, {"environment", environment}};
  return result;
}
} // namespace xenon::launcher_next
