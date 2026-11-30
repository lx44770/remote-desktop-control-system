#pragma once

#include <map>
#include <string>

namespace rdp::json {

// R2 侧信道使用的最小 JSON 值：仅对象/字符串/数字/布尔/null，不支持数组。
class Value {
 public:
  enum class Type {
    kNull,
    kBool,
    kNumber,
    kString,
    kObject,
  };

  Value();
  explicit Value(bool value);
  explicit Value(double value);
  explicit Value(std::string value);

  static Value Object();

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::kNull; }
  bool is_bool() const { return type_ == Type::kBool; }
  bool is_number() const { return type_ == Type::kNumber; }
  bool is_string() const { return type_ == Type::kString; }
  bool is_object() const { return type_ == Type::kObject; }

  bool AsBool(bool fallback = false) const;
  double AsNumber(double fallback = 0.0) const;
  const std::string& AsString() const { return string_; }
  const std::map<std::string, Value>& items() const { return object_; }

  const Value* Find(const std::string& key) const;
  Value* Find(const std::string& key);
  void Set(const std::string& key, Value value);

  std::string GetString(const std::string& key, const std::string& fallback = {}) const;
  bool GetBool(const std::string& key, bool fallback = false) const;
  double GetNumber(const std::string& key, double fallback = 0.0) const;

 private:
  Type type_ = Type::kNull;
  bool bool_ = false;
  double number_ = 0.0;
  std::string string_;
  std::map<std::string, Value> object_;
};

// 解析失败时返回 false；error 可携带位置信息。
bool Parse(const std::string& text, Value* out, std::string* error = nullptr);
std::string Serialize(const Value& value);

}  // namespace rdp::json
