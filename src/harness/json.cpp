#include "json.h"

#include <cstdlib>
#include <cstring>

namespace harness {

class JsonParser {
 public:
  explicit JsonParser(const std::string& text) : s_(text) {}

  bool parse(Json& out, std::string& error) {
    if (!value(out, 0) || (skip_space(), pos_ != s_.size())) {
      error = "JSON error at byte " + std::to_string(pos_) + (error_.empty() ? "" : ": " + error_);
      return false;
    }
    return true;
  }

 private:
  static constexpr int kMaxDepth = 64;

  void skip_space() {
    while (pos_ < s_.size() &&
           (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n'))
      ++pos_;
  }
  bool fail(const char* what) {
    error_ = what;
    return false;
  }
  bool literal(const char* word) {
    const size_t n = std::strlen(word);
    if (s_.compare(pos_, n, word) != 0) return fail("unexpected token");
    pos_ += n;
    return true;
  }

  bool value(Json& out, int depth) {
    if (depth > kMaxDepth) return fail("nesting too deep");
    skip_space();
    if (pos_ >= s_.size()) return fail("unexpected end");
    const char c = s_[pos_];
    if (c == '{') return object(out, depth);
    if (c == '[') return array(out, depth);
    if (c == '"') {
      out.type_ = Json::Type::String;
      return string(out.string_);
    }
    if (c == 't' || c == 'f') {
      out.type_ = Json::Type::Bool;
      out.bool_ = c == 't';
      return literal(c == 't' ? "true" : "false");
    }
    if (c == 'n') {
      out.type_ = Json::Type::Null;
      return literal("null");
    }
    char* end = nullptr;
    out.number_ = std::strtod(s_.c_str() + pos_, &end);
    if (end == s_.c_str() + pos_) return fail("unexpected character");
    out.type_ = Json::Type::Number;
    pos_ = static_cast<size_t>(end - s_.c_str());
    return true;
  }

  bool string(std::string& out) {
    ++pos_;  // opening quote
    while (pos_ < s_.size()) {
      const char c = s_[pos_++];
      if (c == '"') return true;
      if (c != '\\') {
        out += c;
        continue;
      }
      if (pos_ >= s_.size()) break;
      const char e = s_[pos_++];
      switch (e) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          if (pos_ + 4 > s_.size()) return fail("bad \\u escape");
          const unsigned code = std::strtoul(s_.substr(pos_, 4).c_str(), nullptr, 16);
          pos_ += 4;
          // Basic multilingual plane only, as UTF-8.
          if (code < 0x80) {
            out += static_cast<char>(code);
          } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
          } else {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
          }
          break;
        }
        default: out += e; break;
      }
    }
    return fail("unterminated string");
  }

  bool array(Json& out, int depth) {
    out.type_ = Json::Type::Array;
    ++pos_;
    skip_space();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      return true;
    }
    for (;;) {
      out.items_.emplace_back();
      if (!value(out.items_.back(), depth + 1)) return false;
      skip_space();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
      } else if (pos_ < s_.size() && s_[pos_] == ']') {
        ++pos_;
        return true;
      } else {
        return fail("expected , or ]");
      }
    }
  }

  bool object(Json& out, int depth) {
    out.type_ = Json::Type::Object;
    ++pos_;
    skip_space();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      return true;
    }
    for (;;) {
      skip_space();
      if (pos_ >= s_.size() || s_[pos_] != '"') return fail("expected member name");
      std::string key;
      if (!string(key)) return false;
      skip_space();
      if (pos_ >= s_.size() || s_[pos_] != ':') return fail("expected :");
      ++pos_;
      out.members_.emplace_back(std::move(key), Json());
      if (!value(out.members_.back().second, depth + 1)) return false;
      skip_space();
      if (pos_ < s_.size() && s_[pos_] == ',') {
        ++pos_;
      } else if (pos_ < s_.size() && s_[pos_] == '}') {
        ++pos_;
        return true;
      } else {
        return fail("expected , or }");
      }
    }
  }

  const std::string& s_;
  size_t pos_ = 0;
  std::string error_;
};

bool Json::parse(const std::string& text, Json& out, std::string& error) {
  out = Json();
  return JsonParser(text).parse(out, error);
}

const Json& Json::operator[](const std::string& key) const {
  static const Json kNull;
  for (const auto& member : members_)
    if (member.first == key) return member.second;
  return kNull;
}

}  // namespace harness
