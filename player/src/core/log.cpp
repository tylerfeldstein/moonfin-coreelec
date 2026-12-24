// SPDX-License-Identifier: GPL-2.0-or-later
#include "log.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

extern "C" {
#include <libavutil/log.h>
}

#include "common.h"

namespace maml {

const char *error_name(int code)
{
  switch (code) {
  case MAML_OK: return "ok";
  case MAML_ERR_INVALID: return "invalid";
  case MAML_ERR_STATE: return "state";
  case MAML_ERR_IO: return "io";
  case MAML_ERR_UNSUPPORTED: return "unsupported";
  case MAML_ERR_NOMEM: return "nomem";
  case MAML_ERR_TIMEOUT: return "timeout";
  case MAML_ERR_DEVICE: return "device";
  case MAML_ERR_INTERNAL: return "internal";
  case kErrAgain: return "again";
  default: return "unknown";
  }
}

// ---------------------------------------------------------------- redaction

static const char *const kSecretKeys[] = {
    "api_key", "apikey", "access_token", "token", "x-emby-token", "x-mediabrowser-token",
    "authorization", "x-emby-authorization", "cookie", "set-cookie", "password",
};

static std::string lower(const std::string &s)
{
  std::string o(s);
  for (char &c : o)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return o;
}

bool is_secret_header(const std::string &name)
{
  std::string n = lower(name);
  for (const char *k : kSecretKeys)
    if (n == k)
      return true;
  return false;
}

static bool key_char(char c)
{
  return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-';
}

std::string redact_text(const std::string &text)
{
  std::string low = lower(text);
  std::string out;
  out.reserve(text.size());
  size_t i = 0;
  while (i < text.size()) {
    // Find the longest secret key that starts at i on a key boundary and is
    // followed by '=' or ':' (optionally after spaces).
    size_t value_at = std::string::npos;
    bool header_style = false;
    if (key_char(text[i]) && (i == 0 || !key_char(text[i - 1]))) {
      size_t best = 0;
      for (const char *k : kSecretKeys) {
        size_t n = strlen(k);
        if (low.compare(i, n, k) == 0 && (i + n == text.size() || !key_char(text[i + n])) && n > best)
          best = n;
      }
      if (best) {
        size_t j = i + best;
        // JSON: "X-Emby-Token": "..." (the key's closing quote).
        if (i > 0 && text[i - 1] == '"' && j < text.size() && text[j] == '"')
          j++;
        while (j < text.size() && text[j] == ' ')
          j++;
        if (j < text.size() && (text[j] == '=' || text[j] == ':')) {
          header_style = text[j] == ':';
          j++;
          while (j < text.size() && text[j] == ' ')
            j++;
          value_at = j;
        }
      }
    }
    if (value_at == std::string::npos) {
      out += text[i++];
      continue;
    }
    out.append(text, i, value_at - i);
    size_t j = value_at;
    if (j < text.size() && (text[j] == '"' || text[j] == '\'')) {
      char q = text[j];
      size_t e = text.find(q, j + 1);
      j = e == std::string::npos ? text.size() : e + 1;
    } else if (header_style) {
      // A header value runs to the end of the line (Authorization values
      // contain spaces and commas).
      while (j < text.size() && text[j] != '\r' && text[j] != '\n')
        j++;
    } else {
      while (j < text.size() && text[j] != '&' && text[j] != ' ' && text[j] != ',' && text[j] != '"' &&
             text[j] != '\'' && text[j] != '\r' && text[j] != '\n' && text[j] != ';' && text[j] != '}' &&
             text[j] != ')' && text[j] != '#')
        j++;
    }
    out += "REDACTED";
    i = j;
  }
  return out;
}

std::string redact_url(const std::string &url)
{
  std::string u = url;
  // user:password@host
  size_t scheme = u.find("://");
  if (scheme != std::string::npos) {
    size_t host = scheme + 3;
    size_t slash = u.find('/', host);
    size_t at = u.find('@', host);
    if (at != std::string::npos && (slash == std::string::npos || at < slash))
      u = u.substr(0, host) + "REDACTED@" + u.substr(at + 1);
  }
  return redact_text(u);
}

// ---------------------------------------------------------------- log

static std::atomic<int> g_level{static_cast<int>(LogLevel::Info)};
static const auto g_t0 = std::chrono::steady_clock::now();
static std::mutex g_log_mutex;

static void write_line(LogLevel level, const char *tag, const std::string &msg)
{
  static const char kLetters[] = {'E', 'W', 'I', 'D'};
  double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count();
  std::string clean = redact_text(msg);
  while (!clean.empty() && (clean.back() == '\n' || clean.back() == '\r'))
    clean.pop_back();
  std::lock_guard<std::mutex> l(g_log_mutex);
  fprintf(stderr, "[maml %9.3f %c %s] %s\n", t, kLetters[static_cast<int>(level)], tag, clean.c_str());
}

bool log_enabled(LogLevel level)
{
  return static_cast<int>(level) <= g_level.load(std::memory_order_relaxed);
}

void logf(LogLevel level, const char *tag, const char *fmt, ...)
{
  if (!log_enabled(level))
    return;
  char buf[2048];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  write_line(level, tag, buf);
}

// FFmpeg's log, through the same redaction (the http protocol logs URLs).
static void av_log_cb(void *avcl, int level, const char *fmt, va_list vl)
{
  if (level > av_log_get_level())
    return;
  static thread_local std::string pending;
  char buf[1024];
  int print_prefix = 1;
  av_log_format_line2(avcl, level, fmt, vl, buf, sizeof(buf), &print_prefix);
  pending += buf;
  if (pending.empty() || pending.back() != '\n')
    return;
  LogLevel l = level <= AV_LOG_ERROR ? LogLevel::Error
               : level <= AV_LOG_WARNING ? LogLevel::Warn
               : level <= AV_LOG_INFO ? LogLevel::Info
                                      : LogLevel::Debug;
  write_line(l, "ffmpeg", pending);
  pending.clear();
}

void log_init()
{
  static std::once_flag once;
  std::call_once(once, [] {
    const char *e = getenv("MAML_LOG");
    std::string v = e ? lower(e) : "";
    if (v == "error")
      g_level = static_cast<int>(LogLevel::Error);
    else if (v == "warn" || v == "warning")
      g_level = static_cast<int>(LogLevel::Warn);
    else if (v == "debug")
      g_level = static_cast<int>(LogLevel::Debug);
    else
      g_level = static_cast<int>(LogLevel::Info);
    av_log_set_level(v == "debug" ? AV_LOG_VERBOSE : AV_LOG_WARNING);
    av_log_set_callback(av_log_cb);
  });
}

}  // namespace maml
