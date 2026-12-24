// SPDX-License-Identifier: GPL-2.0-or-later
#include "options.h"

#include <cmath>

#include "json.h"
#include "log.h"
#include "../subs/external_subs.h"

namespace maml {

const char *dv_policy_name(DvPolicy p)
{
  switch (p) {
  case DvPolicy::Auto: return "auto";
  case DvPolicy::Fel: return "fel";
  case DvPolicy::Mel: return "mel";
  case DvPolicy::Off: return "off";
  }
  return "?";
}

const char *hdr_type_name(HdrType t)
{
  switch (t) {
  case HdrType::Sdr: return "sdr";
  case HdrType::Hdr10: return "hdr10";
  case HdrType::Hdr10Plus: return "hdr10plus";
  case HdrType::Hlg: return "hlg";
  case HdrType::DolbyVision: return "dolby_vision";
  }
  return "?";
}

namespace {

bool want(const JsonValue &root, const char *key, JsonValue::Type type, const JsonValue *&v, std::string *error)
{
  v = root.get(key);
  if (!v || v->type == JsonValue::Type::Null) {
    v = nullptr;
    return true;
  }
  if (v->type != type) {
    if (error)
      *error = std::string("option \"") + key + "\" has the wrong type";
    return false;
  }
  return true;
}

bool get_int(const JsonValue &root, const char *key, int &out, int lo, int hi, std::string *error)
{
  const JsonValue *v;
  if (!want(root, key, JsonValue::Type::Number, v, error))
    return false;
  if (!v)
    return true;
  if (v->num != std::floor(v->num) || v->num < lo || v->num > hi) {
    if (error)
      *error = std::string("option \"") + key + "\" out of range";
    return false;
  }
  out = static_cast<int>(v->num);
  return true;
}

bool get_bool(const JsonValue &root, const char *key, bool &out, std::string *error)
{
  const JsonValue *v;
  if (!want(root, key, JsonValue::Type::Bool, v, error))
    return false;
  if (v)
    out = v->b;
  return true;
}

bool get_str(const JsonValue &root, const char *key, std::string &out, std::string *error)
{
  const JsonValue *v;
  if (!want(root, key, JsonValue::Type::String, v, error))
    return false;
  if (v)
    out = v->s;
  return true;
}

}  // namespace

bool parse_options(const std::string &json, PlayerOptions &o, std::string *error)
{
  JsonValue root;
  if (!json_parse(json, root, error))
    return false;
  if (root.type == JsonValue::Type::Null)
    return true;
  if (!root.is_object()) {
    if (error)
      *error = "options must be a JSON object";
    return false;
  }
  if (!get_int(root, "audio", o.audio_index, -1, 1 << 20, error) ||
      !get_int(root, "subtitle", o.subtitle_index, -1, 1 << 20, error) ||
      !get_bool(root, "autoplay", o.autoplay, error) || !get_str(root, "menu_mode", o.menu_mode, error) ||
      !get_bool(root, "match_refresh", o.match_refresh, error) ||
      !get_str(root, "audio_device", o.audio_device, error) || !get_str(root, "user_agent", o.user_agent, error) ||
      !get_int(root, "network_timeout_ms", o.network_timeout_ms, 1000, 600000, error) ||
      !get_int(root, "preroll_ms", o.preroll_ms, 0, 60000, error) ||
      !get_int(root, "max_ahead_ms", o.max_ahead_ms, 500, 600000, error) ||
      !get_int(root, "max_queue_mb", o.max_queue_mb, 4, 1024, error) ||
      !get_bool(root, "standalone", o.standalone, error) ||
      !get_bool(root, "probe_only", o.probe_only, error))
    return false;

  if (const JsonValue *ext = root.get("external_subtitles")) {
    std::vector<ExternalSubtitleSpec> specs;
    if (!parse_external_subtitles(ext, specs, error))
      return false;
    o.external_subtitles = *ext;
  }

  std::string dv;
  if (!get_str(root, "dv", dv, error))
    return false;
  if (!dv.empty()) {
    if (dv == "auto")
      o.dv = DvPolicy::Auto;
    else if (dv == "fel")
      o.dv = DvPolicy::Fel;
    else if (dv == "mel")
      o.dv = DvPolicy::Mel;
    else if (dv == "off")
      o.dv = DvPolicy::Off;
    else {
      if (error)
        *error = "option \"dv\" must be auto, fel, mel or off";
      return false;
    }
  }

  const JsonValue *pt;
  if (!want(root, "passthrough", JsonValue::Type::Array, pt, error))
    return false;
  if (pt) {
    PassthroughCaps caps;
    caps.ac3 = caps.eac3 = caps.truehd = caps.dts = caps.dtshd = false;
    for (const JsonValue &e : pt->arr) {
      if (e.type != JsonValue::Type::String) {
        if (error)
          *error = "option \"passthrough\" must be an array of strings";
        return false;
      }
      if (e.s == "ac3")
        caps.ac3 = true;
      else if (e.s == "eac3")
        caps.eac3 = true;
      else if (e.s == "truehd")
        caps.truehd = true;
      else if (e.s == "dts")
        caps.dts = true;
      else if (e.s == "dtshd")
        caps.dtshd = true;
      else
        MAML_LOGW("core", "unknown passthrough format \"%s\" ignored", e.s.c_str());
    }
    o.passthrough = caps;
  }

  static const char *const kKnown[] = {"audio", "subtitle", "autoplay", "menu_mode", "match_refresh",
                                       "audio_device", "user_agent", "network_timeout_ms", "preroll_ms",
                                       "max_ahead_ms", "max_queue_mb", "dv", "passthrough", "standalone", "probe_only",
                                       "external_subtitles"};
  for (const auto &kv : root.obj) {
    bool known = false;
    for (const char *k : kKnown)
      known = known || kv.first == k;
    if (!known)
      MAML_LOGD("core", "unknown option \"%s\" ignored", kv.first.c_str());
  }
  return true;
}

bool parse_headers(const std::string &json, HeaderList &out, std::string *error)
{
  out.clear();
  JsonValue root;
  if (!json_parse(json, root, error))
    return false;
  if (root.type == JsonValue::Type::Null)
    return true;
  if (!root.is_object()) {
    if (error)
      *error = "headers must be a JSON object";
    return false;
  }
  for (const auto &kv : root.obj) {
    std::string value;
    switch (kv.second.type) {
    case JsonValue::Type::String: value = kv.second.s; break;
    case JsonValue::Type::Bool: value = kv.second.b ? "true" : "false"; break;
    case JsonValue::Type::Number: {
      JsonObject tmp;
      tmp.add("v", kv.second.num);
      std::string t = tmp.str();  // {"v":123}
      value = t.substr(5, t.size() - 6);
      break;
    }
    default:
      if (error)
        *error = "header \"" + kv.first + "\" must be a string";
      return false;
    }
    if (kv.first.empty() || kv.first.find_first_of("\r\n:") != std::string::npos ||
        value.find_first_of("\r\n") != std::string::npos) {
      if (error)
        *error = "header name or value contains CR, LF or ':'";
      return false;
    }
    out.emplace_back(kv.first, value);
  }
  return true;
}

std::string headers_to_http(const HeaderList &headers)
{
  std::string s;
  for (const auto &h : headers)
    s += h.first + ": " + h.second + "\r\n";
  return s;
}

std::string headers_for_log(const HeaderList &headers)
{
  std::string s;
  for (const auto &h : headers) {
    if (!s.empty())
      s += ", ";
    s += h.first + ": " + (is_secret_header(h.first) ? std::string("REDACTED") : redact_text(h.second));
  }
  return s;
}

}  // namespace maml
