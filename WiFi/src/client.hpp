#pragma once
#include <string>
#include <vector>

namespace wifi {
enum class Security {Open,Wpa2,Unsupported};
struct Network {std::string ssid; int dbm; Security security;};
struct State {
    bool scanning=false, connected=false, busy=false, automatic=false;
    std::string status, current, saved;
    std::vector<Network> networks;
};
struct Client {
    State state();
    bool scan();
    bool join(const std::string& ssid,const std::string& password);
    bool automatic(bool on);
    bool connect();
    bool forget();
};
} // namespace wifi
