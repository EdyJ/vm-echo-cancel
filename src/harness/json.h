#pragma once

#include <string>
#include <utility>
#include <vector>

namespace harness {

// A parsed JSON value: enough for the probe's sidecars and the recording-set manifest.
class Json {
 public:
  enum class Type { Null, Bool, Number, String, Array, Object };

  // Returns false and sets `error` (with the byte offset) on malformed input.
  static bool parse(const std::string& text, Json& out, std::string& error);

  Type type() const { return type_; }
  bool is_null() const { return type_ == Type::Null; }

  // Typed accessors return the fallback when the value has another type.
  double number(double fallback = 0.0) const { return type_ == Type::Number ? number_ : fallback; }
  bool boolean(bool fallback = false) const { return type_ == Type::Bool ? bool_ : fallback; }
  const std::string& string() const { return string_; }
  const std::vector<Json>& items() const { return items_; }
  const std::vector<std::pair<std::string, Json>>& members() const { return members_; }

  // Object member, or a null value when absent.
  const Json& operator[](const std::string& key) const;

 private:
  friend class JsonParser;
  Type type_ = Type::Null;
  bool bool_ = false;
  double number_ = 0.0;
  std::string string_;
  std::vector<Json> items_;
  std::vector<std::pair<std::string, Json>> members_;
};

}  // namespace harness
