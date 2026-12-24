// SPDX-License-Identifier: GPL-2.0-or-later
//
// Logging for every module. Lines go to stderr as
//   [maml 12.345 I video] message
// with the seconds since the library loaded, the level and a tag. Every line
// passes through redact_text first, so a token in a URL or header never
// reaches the log. MAML_LOG=error|warn|info|debug sets the level (default
// info). FFmpeg's own log is routed here too, at warning level unless
// MAML_LOG=debug.
#pragma once

#include <string>

namespace maml {

enum class LogLevel { Error = 0, Warn = 1, Info = 2, Debug = 3 };

void log_init();  // idempotent; the core calls it from maml_create
bool log_enabled(LogLevel level);
void logf(LogLevel level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

#define MAML_LOGE(tag, ...) ::maml::logf(::maml::LogLevel::Error, tag, __VA_ARGS__)
#define MAML_LOGW(tag, ...) ::maml::logf(::maml::LogLevel::Warn, tag, __VA_ARGS__)
#define MAML_LOGI(tag, ...) ::maml::logf(::maml::LogLevel::Info, tag, __VA_ARGS__)
#define MAML_LOGD(tag, ...) ::maml::logf(::maml::LogLevel::Debug, tag, __VA_ARGS__)

// Redaction. Values of query parameters and headers that carry credentials
// (api_key, apikey, token, access_token, X-Emby-Token, X-MediaBrowser-Token,
// Authorization, X-Emby-Authorization, Cookie, and Token="..." inside an
// authorization value) become REDACTED, and so does user:password@ in a URL.
std::string redact_url(const std::string &url);
// Free text: finds the same keys anywhere in the text (key=value, key: value,
// Key="value") and replaces the value up to the next delimiter.
std::string redact_text(const std::string &text);
// True for header names whose value is a credential (case-insensitive).
bool is_secret_header(const std::string &name);

}  // namespace maml
