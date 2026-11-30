#pragma once

#include <cstdint>
#include <string>

namespace rdp::invitation {

struct Listener {
  std::string address;
  uint16_t port = 0;
};

bool ParseFirstListener(const std::string& xml, Listener* listener);
bool ParsePreferredListener(const std::string& xml, Listener* listener);
bool RewriteForLoopback(const std::string& xml, const std::string& address, uint16_t port,
                        std::string* rewritten);

}  // namespace rdp::invitation
