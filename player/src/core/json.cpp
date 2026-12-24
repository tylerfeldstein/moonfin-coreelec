// SPDX-License-Identifier: GPL-2.0-or-later
#include "json.h"

#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <locale.h>

namespace maml {

// Numbers are written and read in the C locale whatever locale the host
// process set (a shell may call setlocale).
static locale_t c_locale()
{
  static locale_t loc = newlocale(LC_ALL_MASK, "C", static_cast<locale_t>(0));
  return loc;
}

std::string json_quote(const std::string &s)
{
  std::string o;
  o.reserve(s.size() + 2);
  o += '"';
  for (unsigned char c : s) {
    switch (c) {
    case '"': o += "\\\""; break;
    case '\\': o += "\\\\"; break;
    case '\n': o += "\\n"; break;
    case '\r': o += "\\r"; break;
    case '\t': o += "\\t"; break;
    case '\b': o += "\\b"; break;
    case '\f': o += "\\f"; break;
    default:
      if (c < 0x20) {
        char buf[8];
        snprintf(buf, sizeof(buf), "\\u%04x", c);
        o += buf;
      } else {
        o += static_cast<char>(c);
      }
    }
  }
  o += '"';
  return o;
}

void JsonObject::key(const char *k)
{
  if (!body_.empty())
    body_ += ',';
  body_ += json_quote(k);
  body_ += ':';
}

JsonObject &JsonObject::add(const char *k, const std::string &v)
{
  key(k);
  body_ += json_quote(v);
  return *this;
}

JsonObject &JsonObject::add(const char *k, const char *v)
{
  key(k);
  body_ += v ? json_quote(v) : "null";
  return *this;
}

JsonObject &JsonObject::add(const char *k, int64_t v)
{
  key(k);
  body_ += std::to_string(v);
  return *this;
}

JsonObject &JsonObject::add(const char *k, double v)
{
  key(k);
  if (!std::isfinite(v)) {
    body_ += "null";
  } else {
    char buf[40];
    locale_t old = uselocale(c_locale());
    snprintf(buf, sizeof(buf), "%.10g", v);
    uselocale(old);
    body_ += buf;
  }
  return *this;
}

JsonObject &JsonObject::add(const char *k, bool v)
{
  key(k);
  body_ += v ? "true" : "false";
  return *this;
}

JsonObject &JsonObject::add_raw(const char *k, const std::string &json)
{
  key(k);
  body_ += json.empty() ? "null" : json;
  return *this;
}

JsonObject &JsonObject::add_null(const char *k)
{
  key(k);
  body_ += "null";
  return *this;
}

JsonArray &JsonArray::add_raw(const std::string &json)
{
  if (!body_.empty())
    body_ += ',';
  body_ += json;
  return *this;
}

// ---------------------------------------------------------------- reader

const JsonValue *JsonValue::get(const std::string &k) const
{
  if (type != Type::Object)
    return nullptr;
  for (const auto &kv : obj)
    if (kv.first == k)
      return &kv.second;
  return nullptr;
}

int64_t JsonValue::get_int(const std::string &k, int64_t def) const
{
  const JsonValue *v = get(k);
  return v && v->type == Type::Number ? static_cast<int64_t>(std::llround(v->num)) : def;
}

double JsonValue::get_double(const std::string &k, double def) const
{
  const JsonValue *v = get(k);
  return v && v->type == Type::Number ? v->num : def;
}

bool JsonValue::get_bool(const std::string &k, bool def) const
{
  const JsonValue *v = get(k);
  return v && v->type == Type::Bool ? v->b : def;
}

std::string JsonValue::get_string(const std::string &k, const std::string &def) const
{
  const JsonValue *v = get(k);
  return v && v->type == Type::String ? v->s : def;
}

namespace {

struct Parser {
  const std::string &t;
  size_t i = 0;
  std::string err;
  int depth = 0;

  explicit Parser(const std::string &text) : t(text) {}

  void ws()
  {
    while (i < t.size() && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r'))
      i++;
  }
  bool fail(const char *m)
  {
    if (err.empty())
      err = std::string(m) + " at offset " + std::to_string(i);
    return false;
  }
  bool lit(const char *w)
  {
    size_t n = strlen(w);
    if (t.compare(i, n, w) != 0)
      return fail("bad literal");
    i += n;
    return true;
  }
  static void put_utf8(std::string &o, uint32_t cp)
  {
    if (cp < 0x80) {
      o += static_cast<char>(cp);
    } else if (cp < 0x800) {
      o += static_cast<char>(0xc0 | (cp >> 6));
      o += static_cast<char>(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      o += static_cast<char>(0xe0 | (cp >> 12));
      o += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      o += static_cast<char>(0x80 | (cp & 0x3f));
    } else {
      o += static_cast<char>(0xf0 | (cp >> 18));
      o += static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
      o += static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
      o += static_cast<char>(0x80 | (cp & 0x3f));
    }
  }
  bool hex4(uint32_t &v)
  {
    if (i + 4 > t.size())
      return fail("short \\u escape");
    v = 0;
    for (int k = 0; k < 4; k++) {
      char c = t[i++];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v |= static_cast<uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        v |= static_cast<uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v |= static_cast<uint32_t>(c - 'A' + 10);
      else
        return fail("bad \\u escape");
    }
    return true;
  }
  bool str(std::string &o)
  {
    if (i >= t.size() || t[i] != '"')
      return fail("expected string");
    i++;
    while (i < t.size()) {
      char c = t[i++];
      if (c == '"')
        return true;
      if (static_cast<unsigned char>(c) < 0x20)
        return fail("control character in string");
      if (c != '\\') {
        o += c;
        continue;
      }
      if (i >= t.size())
        break;
      char e = t[i++];
      switch (e) {
      case '"': o += '"'; break;
      case '\\': o += '\\'; break;
      case '/': o += '/'; break;
      case 'b': o += '\b'; break;
      case 'f': o += '\f'; break;
      case 'n': o += '\n'; break;
      case 'r': o += '\r'; break;
      case 't': o += '\t'; break;
      case 'u': {
        uint32_t cp;
        if (!hex4(cp))
          return false;
        if (cp >= 0xd800 && cp < 0xdc00 && i + 6 <= t.size() && t[i] == '\\' && t[i + 1] == 'u') {
          i += 2;
          uint32_t lo;
          if (!hex4(lo))
            return false;
          if (lo >= 0xdc00 && lo < 0xe000)
            cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        }
        put_utf8(o, cp);
        break;
      }
      default:
        return fail("bad escape");
      }
    }
    return fail("unterminated string");
  }
  bool num(double &v)
  {
    const char *start = t.c_str() + i;
    char *end = nullptr;
    v = strtod_l(start, &end, c_locale());
    if (end == start)
      return fail("bad number");
    i += static_cast<size_t>(end - start);
    return true;
  }
  bool value(JsonValue &v)
  {
    if (++depth > 64)
      return fail("nested too deep");
    ws();
    if (i >= t.size())
      return fail("unexpected end");
    char c = t[i];
    bool ok;
    if (c == '{') {
      v.type = JsonValue::Type::Object;
      i++;
      ws();
      ok = true;
      if (i < t.size() && t[i] == '}') {
        i++;
      } else {
        for (;;) {
          ws();
          std::string k;
          if (!str(k)) {
            ok = false;
            break;
          }
          ws();
          if (i >= t.size() || t[i] != ':') {
            ok = fail("expected ':'");
            break;
          }
          i++;
          JsonValue child;
          if (!value(child)) {
            ok = false;
            break;
          }
          v.obj.emplace_back(std::move(k), std::move(child));
          ws();
          if (i < t.size() && t[i] == ',') {
            i++;
            continue;
          }
          if (i < t.size() && t[i] == '}') {
            i++;
            break;
          }
          ok = fail("expected ',' or '}'");
          break;
        }
      }
    } else if (c == '[') {
      v.type = JsonValue::Type::Array;
      i++;
      ws();
      ok = true;
      if (i < t.size() && t[i] == ']') {
        i++;
      } else {
        for (;;) {
          JsonValue child;
          if (!value(child)) {
            ok = false;
            break;
          }
          v.arr.push_back(std::move(child));
          ws();
          if (i < t.size() && t[i] == ',') {
            i++;
            continue;
          }
          if (i < t.size() && t[i] == ']') {
            i++;
            break;
          }
          ok = fail("expected ',' or ']'");
          break;
        }
      }
    } else if (c == '"') {
      v.type = JsonValue::Type::String;
      ok = str(v.s);
    } else if (c == 't') {
      v.type = JsonValue::Type::Bool;
      v.b = true;
      ok = lit("true");
    } else if (c == 'f') {
      v.type = JsonValue::Type::Bool;
      ok = lit("false");
    } else if (c == 'n') {
      v.type = JsonValue::Type::Null;
      ok = lit("null");
    } else {
      v.type = JsonValue::Type::Number;
      ok = num(v.num);
    }
    depth--;
    return ok;
  }
};

}  // namespace

bool json_parse(const std::string &text, JsonValue &out, std::string *error)
{
  out = JsonValue();
  Parser p(text);
  p.ws();
  if (p.i >= text.size())
    return true;
  if (!p.value(out)) {
    if (error)
      *error = p.err;
    return false;
  }
  p.ws();
  if (p.i != text.size()) {
    if (error)
      *error = "trailing data at offset " + std::to_string(p.i);
    return false;
  }
  return true;
}

}  // namespace maml
