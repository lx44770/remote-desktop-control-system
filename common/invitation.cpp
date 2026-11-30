#include "invitation.h"

#include <cstdlib>

namespace rdp::invitation {
namespace {

bool FindListenerTag(const std::string& xml, std::size_t start, std::size_t* begin,
                     std::size_t* end) {
  std::size_t position = start;
  for (;;) {
    const std::size_t tag_begin = xml.find("<L", position);
    if (tag_begin == std::string::npos) {
      return false;
    }
    const std::size_t name_end = tag_begin + 2;
    if (name_end >= xml.size()) {
      return false;
    }
    const char next = xml[name_end];
    const bool is_listener = next == ' ' || next == '\t' || next == '\r' || next == '\n' ||
                             next == '/' || next == '>';
    if (!is_listener) {
      position = name_end;
      continue;
    }
    const std::size_t tag_end = xml.find('>', tag_begin);
    if (tag_end == std::string::npos) {
      return false;
    }
    *begin = tag_begin;
    *end = tag_end + 1;
    return true;
  }
}

bool GetAttribute(const std::string& tag, const std::string& name, std::string* value) {
  const std::string prefix = name + "=\"";
  const std::size_t start = tag.find(prefix);
  if (start == std::string::npos) {
    return false;
  }
  const std::size_t value_start = start + prefix.size();
  const std::size_t end = tag.find('"', value_start);
  if (end == std::string::npos) {
    return false;
  }
  *value = tag.substr(value_start, end - value_start);
  return true;
}

void SetAttribute(std::string* tag, const std::string& name, const std::string& value) {
  const std::string prefix = name + "=\"";
  const std::size_t start = tag->find(prefix);
  if (start == std::string::npos) {
    return;
  }
  const std::size_t value_start = start + prefix.size();
  const std::size_t end = tag->find('"', value_start);
  if (end == std::string::npos) {
    return;
  }
  tag->replace(value_start, end - value_start, value);
}

void RemoveAttribute(std::string* tag, const std::string& name) {
  const std::string prefix = name + "=\"";
  const std::size_t start = tag->find(prefix);
  if (start == std::string::npos) {
    return;
  }
  std::size_t erase_start = start;
  while (erase_start > 0 && (tag->at(erase_start - 1) == ' ' || tag->at(erase_start - 1) == '\t')) {
    --erase_start;
  }
  const std::size_t end = tag->find('"', start + prefix.size());
  if (end == std::string::npos) {
    return;
  }
  tag->erase(erase_start, end + 1 - erase_start);
}

bool IsSelfClosing(const std::string& tag) {
  std::size_t position = tag.size();
  if (position > 0 && tag[position - 1] == '>') {
    --position;
  }
  while (position > 0 && (tag[position - 1] == ' ' || tag[position - 1] == '\t' ||
                          tag[position - 1] == '\r' || tag[position - 1] == '\n')) {
    --position;
  }
  return position > 0 && tag[position - 1] == '/';
}

bool ParseTag(const std::string& tag, Listener* listener) {
  std::string address;
  std::string port_text;
  if (!GetAttribute(tag, "N", &address) || !GetAttribute(tag, "P", &port_text)) {
    return false;
  }
  if (address.empty() || port_text.empty()) {
    return false;
  }
  char* parse_end = nullptr;
  const long port = std::strtol(port_text.c_str(), &parse_end, 10);
  if (parse_end == nullptr || *parse_end != '\0' || port <= 0 || port > 65535) {
    return false;
  }
  listener->address = address;
  listener->port = static_cast<uint16_t>(port);
  return true;
}

}  // namespace

bool ParseFirstListener(const std::string& xml, Listener* listener) {
  if (listener == nullptr) {
    return false;
  }
  std::size_t begin = 0;
  std::size_t end = 0;
  if (!FindListenerTag(xml, 0, &begin, &end)) {
    return false;
  }
  return ParseTag(xml.substr(begin, end - begin), listener);
}

bool ParsePreferredListener(const std::string& xml, Listener* listener) {
  if (listener == nullptr) {
    return false;
  }

  Listener fallback;
  bool has_fallback = false;
  std::size_t cursor = 0;
  for (;;) {
    std::size_t begin = 0;
    std::size_t end = 0;
    if (!FindListenerTag(xml, cursor, &begin, &end)) {
      break;
    }
    Listener candidate;
    if (ParseTag(xml.substr(begin, end - begin), &candidate)) {
      const bool is_ipv4 = candidate.address.find('.') != std::string::npos &&
                           candidate.address.find(':') == std::string::npos &&
                           candidate.address != "0.0.0.0";
      if (is_ipv4) {
        *listener = candidate;
        return true;
      }
      if (!has_fallback) {
        fallback = candidate;
        has_fallback = true;
      }
    }
    cursor = end;
  }

  if (has_fallback) {
    *listener = fallback;
    return true;
  }
  return false;
}

bool RewriteForLoopback(const std::string& xml, const std::string& address, uint16_t port,
                        std::string* rewritten) {
  if (rewritten == nullptr) {
    return false;
  }

  std::size_t first_begin = 0;
  std::size_t first_end = 0;
  if (!FindListenerTag(xml, 0, &first_begin, &first_end)) {
    return false;
  }

  std::string tag = xml.substr(first_begin, first_end - first_begin);
  Listener original;
  if (!ParseTag(tag, &original)) {
    return false;
  }

  SetAttribute(&tag, "N", address);
  SetAttribute(&tag, "P", std::to_string(port));
  RemoveAttribute(&tag, "U");

  std::string result = xml.substr(0, first_begin);
  result += tag;

  std::size_t cursor = first_end;
  for (;;) {
    std::size_t begin = 0;
    std::size_t end = 0;
    if (!FindListenerTag(xml, cursor, &begin, &end)) {
      result += xml.substr(cursor);
      break;
    }
    result += xml.substr(cursor, begin - cursor);
    if (IsSelfClosing(xml.substr(begin, end - begin))) {
      cursor = end;
    } else {
      const std::size_t closing = xml.find("</L>", end);
      if (closing == std::string::npos) {
        return false;
      }
      cursor = closing + 4;
    }
  }

  *rewritten = std::move(result);
  return true;
}

}  // namespace rdp::invitation
