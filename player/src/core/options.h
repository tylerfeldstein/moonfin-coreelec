// SPDX-License-Identifier: GPL-2.0-or-later
//
// options_json and headers_json of maml_open.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "media_types.h"

namespace maml {

using HeaderList = std::vector<std::pair<std::string, std::string>>;

// Unknown keys are ignored (logged at debug); a key of the wrong type is an
// error. Empty or null text gives the defaults.
bool parse_options(const std::string &json, PlayerOptions &out, std::string *error);
// A JSON object of string values; numbers and bools are turned into text.
// Names or values with CR or LF are refused (header injection).
bool parse_headers(const std::string &json, HeaderList &out, std::string *error);
// "Name: value\r\n" lines, the form libavformat's http "headers" option takes.
std::string headers_to_http(const HeaderList &headers);
// For logs: names with secret values replaced.
std::string headers_for_log(const HeaderList &headers);

}  // namespace maml
