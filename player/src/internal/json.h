// SPDX-License-Identifier: GPL-2.0-or-later
//
// A small JSON writer and reader. The writer builds event objects; the
// reader parses headers_json and options_json. Both are enough for the
// player and nothing more (UTF-8 in, UTF-8 out, numbers as double).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace maml {

// Escapes a string as a JSON string literal, quotes included.
std::string json_quote(const std::string &s);

// Builds one JSON object: JsonObject().add("type", "state").add("ms", 5).str()
class JsonObject {
 public:
  JsonObject &add(const char *key, const std::string &v);
  JsonObject &add(const char *key, const char *v);  // nullptr writes null
  JsonObject &add(const char *key, int64_t v);
  JsonObject &add(const char *key, int v) { return add(key, static_cast<int64_t>(v)); }
  JsonObject &add(const char *key, unsigned v) { return add(key, static_cast<int64_t>(v)); }
  JsonObject &add(const char *key, double v);
  JsonObject &add(const char *key, bool v);
  JsonObject &add_raw(const char *key, const std::string &json);  // already JSON text
  JsonObject &add_null(const char *key);
  std::string str() const { return "{" + body_ + "}"; }
  bool empty() const { return body_.empty(); }

 private:
  void key(const char *k);
  std::string body_;
};

// Builds one JSON array of raw JSON values.
class JsonArray {
 public:
  JsonArray &add_raw(const std::string &json);
  std::string str() const { return "[" + body_ + "]"; }

 private:
  std::string body_;
};

// Parsed value.
struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool b = false;
  double num = 0;
  std::string s;
  std::vector<JsonValue> arr;
  std::vector<std::pair<std::string, JsonValue>> obj;  // in document order

  bool is_object() const { return type == Type::Object; }
  const JsonValue *get(const std::string &key) const;  // nullptr when absent or not an object
  // Typed reads with a default when absent or of another type.
  int64_t get_int(const std::string &key, int64_t def) const;
  double get_double(const std::string &key, double def) const;
  bool get_bool(const std::string &key, bool def) const;
  std::string get_string(const std::string &key, const std::string &def) const;
};

// Parses text; returns false with a message on error. Empty text or only
// whitespace parses as null.
bool json_parse(const std::string &text, JsonValue &out, std::string *error = nullptr);

}  // namespace maml
