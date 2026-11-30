#include "common/json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace rdp::json {
namespace {

constexpr int kMaxDepth = 8;

void AppendUtf8(unsigned int code_point, std::string* out) {
  if (code_point <= 0x7F) {
    out->push_back(static_cast<char>(code_point));
  } else if (code_point <= 0x7FF) {
    out->push_back(static_cast<char>(0xC0 | (code_point >> 6)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else if (code_point <= 0xFFFF) {
    out->push_back(static_cast<char>(0xE0 | (code_point >> 12)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  } else {
    out->push_back(static_cast<char>(0xF0 | (code_point >> 18)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3F)));
    out->push_back(static_cast<char>(0x80 | (code_point & 0x3F)));
  }
}

int HexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

class Parser {
 public:
  explicit Parser(const std::string& text) : text_(text) {}

  bool ParseDocument(Value* out, std::string* error) {
    if (!ParseValueInternal(out, 0, error)) {
      return false;
    }
    SkipSpace();
    if (pos_ != text_.size()) {
      return Fail(error, "trailing characters");
    }
    return true;
  }

 private:
  bool Fail(std::string* error, const char* message) {
    if (error != nullptr) {
      *error = std::string(message) + " at offset " + std::to_string(pos_);
    }
    return false;
  }

  void SkipSpace() {
    while (pos_ < text_.size()) {
      const char c = text_[pos_];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool ParseValueInternal(Value* out, int depth, std::string* error) {
    if (depth > kMaxDepth) {
      return Fail(error, "nesting too deep");
    }
    SkipSpace();
    if (pos_ >= text_.size()) {
      return Fail(error, "unexpected end");
    }

    const char c = text_[pos_];
    if (c == '{') {
      return ParseObject(out, depth, error);
    }
    if (c == '[') {
      return Fail(error, "arrays are not supported");
    }
    if (c == '"') {
      std::string value;
      if (!ParseString(&value, error)) {
        return false;
      }
      *out = Value(std::move(value));
      return true;
    }
    if (c == 't') {
      return ParseLiteral("true", Value(true), out, error);
    }
    if (c == 'f') {
      return ParseLiteral("false", Value(false), out, error);
    }
    if (c == 'n') {
      return ParseLiteral("null", Value(), out, error);
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
      return ParseNumber(out, error);
    }
    return Fail(error, "unexpected character");
  }

  bool ParseLiteral(const char* literal, const Value& value, Value* out, std::string* error) {
    const std::size_t length = std::char_traits<char>::length(literal);
    if (text_.compare(pos_, length, literal) != 0) {
      return Fail(error, "invalid literal");
    }
    pos_ += length;
    *out = value;
    return true;
  }

  bool ParseNumber(Value* out, std::string* error) {
    const std::size_t start = pos_;
    if (text_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= text_.size()) {
      return Fail(error, "invalid number");
    }
    if (text_[pos_] == '0') {
      ++pos_;
    } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
    } else {
      return Fail(error, "invalid number");
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      const std::size_t digits = pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
      if (pos_ == digits) {
        return Fail(error, "invalid number");
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
        ++pos_;
      }
      const std::size_t digits = pos_;
      while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') {
        ++pos_;
      }
      if (pos_ == digits) {
        return Fail(error, "invalid number");
      }
    }

    const std::string token = text_.substr(start, pos_ - start);
    char* end = nullptr;
    const double value = std::strtod(token.c_str(), &end);
    if (end == nullptr || *end != '\0') {
      return Fail(error, "invalid number");
    }
    *out = Value(value);
    return true;
  }

  bool ParseString(std::string* out, std::string* error) {
    if (pos_ >= text_.size() || text_[pos_] != '"') {
      return Fail(error, "expected string");
    }
    ++pos_;
    out->clear();
    while (pos_ < text_.size()) {
      const char c = text_[pos_++];
      if (c == '"') {
        return true;
      }
      if (static_cast<unsigned char>(c) < 0x20) {
        return Fail(error, "control character in string");
      }
      if (c != '\\') {
        out->push_back(c);
        continue;
      }
      if (pos_ >= text_.size()) {
        return Fail(error, "unexpected end of escape");
      }
      const char escape = text_[pos_++];
      switch (escape) {
        case '"':
          out->push_back('"');
          break;
        case '\\':
          out->push_back('\\');
          break;
        case '/':
          out->push_back('/');
          break;
        case 'b':
          out->push_back('\b');
          break;
        case 'f':
          out->push_back('\f');
          break;
        case 'n':
          out->push_back('\n');
          break;
        case 'r':
          out->push_back('\r');
          break;
        case 't':
          out->push_back('\t');
          break;
        case 'u': {
          unsigned int code_point = 0;
          if (!ParseHex4(&code_point, error)) {
            return false;
          }
          if (code_point >= 0xD800 && code_point <= 0xDBFF) {
            // 代理对：继续读取 \uDC00..\uDFFF
            if (pos_ + 1 < text_.size() && text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
              pos_ += 2;
              unsigned int low = 0;
              if (!ParseHex4(&low, error)) {
                return false;
              }
              if (low >= 0xDC00 && low <= 0xDFFF) {
                code_point = 0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
              } else {
                AppendUtf8(0xFFFD, out);
                code_point = low;
              }
            } else {
              code_point = 0xFFFD;
            }
          }
          AppendUtf8(code_point, out);
          break;
        }
        default:
          return Fail(error, "invalid escape");
      }
    }
    return Fail(error, "unterminated string");
  }

  bool ParseHex4(unsigned int* value, std::string* error) {
    if (pos_ + 4 > text_.size()) {
      return Fail(error, "invalid unicode escape");
    }
    unsigned int result = 0;
    for (int i = 0; i < 4; ++i) {
      const int digit = HexValue(text_[pos_++]);
      if (digit < 0) {
        return Fail(error, "invalid unicode escape");
      }
      result = (result << 4) | static_cast<unsigned int>(digit);
    }
    *value = result;
    return true;
  }

  bool ParseObject(Value* out, int depth, std::string* error) {
    ++pos_;  // '{'
    Value object = Value::Object();
    SkipSpace();
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      *out = std::move(object);
      return true;
    }
    while (true) {
      SkipSpace();
      std::string key;
      if (!ParseString(&key, error)) {
        return false;
      }
      SkipSpace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return Fail(error, "expected ':'");
      }
      ++pos_;
      Value value;
      if (!ParseValueInternal(&value, depth + 1, error)) {
        return false;
      }
      object.Set(key, std::move(value));
      SkipSpace();
      if (pos_ < text_.size() && text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (pos_ < text_.size() && text_[pos_] == '}') {
        ++pos_;
        *out = std::move(object);
        return true;
      }
      return Fail(error, "expected ',' or '}'");
    }
  }

  const std::string& text_;
  std::size_t pos_ = 0;
};

void SerializeString(const std::string& text, std::string* out) {
  out->push_back('"');
  for (const char c : text) {
    switch (c) {
      case '"':
        out->append("\\\"");
        break;
      case '\\':
        out->append("\\\\");
        break;
      case '\b':
        out->append("\\b");
        break;
      case '\f':
        out->append("\\f");
        break;
      case '\n':
        out->append("\\n");
        break;
      case '\r':
        out->append("\\r");
        break;
      case '\t':
        out->append("\\t");
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buffer[8]{};
          std::snprintf(buffer, sizeof(buffer), "\\u%04X",
                        static_cast<unsigned int>(static_cast<unsigned char>(c)));
          out->append(buffer);
        } else {
          out->push_back(c);
        }
        break;
    }
  }
  out->push_back('"');
}

void SerializeValue(const Value& value, std::string* out) {
  switch (value.type()) {
    case Value::Type::kNull:
      out->append("null");
      break;
    case Value::Type::kBool:
      out->append(value.AsBool() ? "true" : "false");
      break;
    case Value::Type::kNumber: {
      const double number = value.AsNumber();
      if (!std::isfinite(number)) {
        out->append("null");
        break;
      }
      char buffer[40]{};
      if (number == std::floor(number) && std::fabs(number) <= 9007199254740992.0) {
        std::snprintf(buffer, sizeof(buffer), "%.0f", number);
      } else {
        std::snprintf(buffer, sizeof(buffer), "%.17g", number);
      }
      out->append(buffer);
      break;
    }
    case Value::Type::kString:
      SerializeString(value.AsString(), out);
      break;
    case Value::Type::kObject: {
      out->push_back('{');
      bool first = true;
      for (const auto& item : value.items()) {
        if (!first) {
          out->push_back(',');
        }
        first = false;
        SerializeString(item.first, out);
        out->push_back(':');
        SerializeValue(item.second, out);
      }
      out->push_back('}');
      break;
    }
  }
}

}  // namespace

Value::Value() = default;

Value::Value(bool value) : type_(Type::kBool), bool_(value) {}

Value::Value(double value) : type_(Type::kNumber), number_(value) {}

Value::Value(std::string value) : type_(Type::kString), string_(std::move(value)) {}

Value Value::Object() {
  Value value;
  value.type_ = Type::kObject;
  return value;
}

bool Value::AsBool(bool fallback) const {
  return type_ == Type::kBool ? bool_ : fallback;
}

double Value::AsNumber(double fallback) const {
  return type_ == Type::kNumber ? number_ : fallback;
}

const Value* Value::Find(const std::string& key) const {
  if (type_ != Type::kObject) {
    return nullptr;
  }
  const auto item = object_.find(key);
  return item == object_.end() ? nullptr : &item->second;
}

Value* Value::Find(const std::string& key) {
  if (type_ != Type::kObject) {
    return nullptr;
  }
  const auto item = object_.find(key);
  return item == object_.end() ? nullptr : &item->second;
}

void Value::Set(const std::string& key, Value value) {
  if (type_ != Type::kObject) {
    type_ = Type::kObject;
    object_.clear();
  }
  object_[key] = std::move(value);
}

std::string Value::GetString(const std::string& key, const std::string& fallback) const {
  const Value* value = Find(key);
  return value != nullptr && value->is_string() ? value->AsString() : fallback;
}

bool Value::GetBool(const std::string& key, bool fallback) const {
  const Value* value = Find(key);
  return value != nullptr && value->is_bool() ? value->AsBool() : fallback;
}

double Value::GetNumber(const std::string& key, double fallback) const {
  const Value* value = Find(key);
  return value != nullptr && value->is_number() ? value->AsNumber() : fallback;
}

bool Parse(const std::string& text, Value* out, std::string* error) {
  if (out == nullptr) {
    if (error != nullptr) {
      *error = "null output";
    }
    return false;
  }
  Parser parser(text);
  return parser.ParseDocument(out, error);
}

std::string Serialize(const Value& value) {
  std::string result;
  SerializeValue(value, &result);
  return result;
}

}  // namespace rdp::json
