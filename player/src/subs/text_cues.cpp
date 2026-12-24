// SPDX-License-Identifier: GPL-2.0-or-later
//
// Text subtitle payloads to cue text. See text_cues.h.
#include "text_cues.h"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace maml {
namespace subs {
namespace {

void append_utf8(std::string &out, uint32_t cp)
{
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x110000) {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

// Length in bytes of the UTF-8 sequence starting with byte c (1 for a stray
// continuation byte, so a broken string still advances).
size_t utf8_len(unsigned char c)
{
  if (c >= 0xF0 && c < 0xF8)
    return 4;
  if (c >= 0xE0)
    return c < 0xF0 ? 3 : 1;
  if (c >= 0xC0)
    return 2;
  return 1;
}

// Tags for the simple styles, in the order they are opened.
struct StyleState {
  bool b = false, i = false, u = false;
};

void close_all(std::string &out, StyleState &s)
{
  if (s.u)
    out += "</u>";
  if (s.i)
    out += "</i>";
  if (s.b)
    out += "</b>";
  s = StyleState{};
}

// Moves from style a to style b: closes what b lacks (innermost first, so
// the tags stay nested) and opens what b adds.
void transition(std::string &out, StyleState &cur, const StyleState &want)
{
  if ((cur.b && !want.b) || (cur.i && !want.i) || (cur.u && !want.u)) {
    StyleState keep = cur;
    close_all(out, cur);
    // Reopen the ones still wanted.
    keep.b = keep.b && want.b;
    keep.i = keep.i && want.i;
    keep.u = keep.u && want.u;
    transition(out, cur, keep);
  }
  if (want.b && !cur.b)
    out += "<b>";
  if (want.i && !cur.i)
    out += "<i>";
  if (want.u && !cur.u)
    out += "<u>";
  cur.b = want.b;
  cur.i = want.i;
  cur.u = want.u;
}

}  // namespace

std::string normalize_lines(const std::string &in)
{
  std::string s;
  s.reserve(in.size());
  size_t i = 0;
  if (in.size() >= 3 && static_cast<unsigned char>(in[0]) == 0xEF && static_cast<unsigned char>(in[1]) == 0xBB &&
      static_cast<unsigned char>(in[2]) == 0xBF)
    i = 3;
  for (; i < in.size(); i++) {
    char c = in[i];
    if (c == '\r') {
      s += '\n';
      if (i + 1 < in.size() && in[i + 1] == '\n')
        i++;
    } else if (c != '\0') {
      s += c;
    }
  }
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
    s.pop_back();
  size_t start = 0;
  while (start < s.size() && s[start] == '\n')
    start++;
  return s.substr(start);
}

std::string srt_payload_to_text(const uint8_t *data, size_t size)
{
  if (!data || !size)
    return std::string();
  return normalize_lines(std::string(reinterpret_cast<const char *>(data), size));
}

std::string webvtt_payload_to_text(const uint8_t *data, size_t size, const std::string &settings)
{
  std::string in = data && size ? normalize_lines(std::string(reinterpret_cast<const char *>(data), size)) : "";
  std::string out;
  out.reserve(in.size());

  // Line position from the settings: "line:10%", "line:0", "line:-1",
  // optionally followed by ",start|center|end". Upper half means top.
  bool top = false;
  size_t lp = settings.find("line:");
  if (lp != std::string::npos) {
    const char *v = settings.c_str() + lp + 5;
    char *end = nullptr;
    double n = strtod(v, &end);
    if (end != v) {
      if (*end == '%')
        top = n < 50.0;
      else
        top = n >= 0.0;  // a line number counts from the top; negative from the bottom
    }
  }
  if (top && !in.empty())
    out += "{\\an8}";

  for (size_t i = 0; i < in.size();) {
    char c = in[i];
    if (c == '<') {
      size_t close = in.find('>', i);
      if (close == std::string::npos) {
        out += in.substr(i);
        break;
      }
      std::string tag = in.substr(i + 1, close - i - 1);
      bool closing = !tag.empty() && tag[0] == '/';
      std::string name = tag.substr(closing ? 1 : 0);
      size_t stop = name.find_first_of(" .\t");
      if (stop != std::string::npos)
        name.resize(stop);
      if (name == "i" || name == "b" || name == "u")
        out += std::string("<") + (closing ? "/" : "") + name + ">";
      // Every other tag (v, c, lang, ruby, rt, timestamps) is dropped.
      i = close + 1;
      continue;
    }
    if (c == '&') {
      size_t semi = in.find(';', i);
      if (semi != std::string::npos && semi - i <= 10) {
        std::string ent = in.substr(i + 1, semi - i - 1);
        bool ok = true;
        if (ent == "amp")
          out += '&';
        else if (ent == "lt")
          out += '<';
        else if (ent == "gt")
          out += '>';
        else if (ent == "quot")
          out += '"';
        else if (ent == "apos")
          out += '\'';
        else if (ent == "nbsp")
          append_utf8(out, 0xA0);
        else if (ent == "lrm")
          append_utf8(out, 0x200E);
        else if (ent == "rlm")
          append_utf8(out, 0x200F);
        else if (ent.size() > 1 && ent[0] == '#') {
          bool hex = ent[1] == 'x' || ent[1] == 'X';
          char *end = nullptr;
          unsigned long cp = strtoul(ent.c_str() + (hex ? 2 : 1), &end, hex ? 16 : 10);
          if (end && *end == '\0' && cp > 0 && cp < 0x110000)
            append_utf8(out, static_cast<uint32_t>(cp));
          else
            ok = false;
        } else
          ok = false;
        if (ok) {
          i = semi + 1;
          continue;
        }
      }
    }
    out += c;
    i++;
  }
  return out;
}

std::string movtext_payload_to_text(const uint8_t *data, size_t size)
{
  if (!data || size < 2)
    return std::string();
  size_t len = (static_cast<size_t>(data[0]) << 8) | data[1];
  if (len == 0)
    return std::string();
  if (len > size - 2)
    len = size - 2;
  const char *text = reinterpret_cast<const char *>(data + 2);

  // Characters and their byte offsets.
  std::vector<size_t> char_at;
  for (size_t i = 0; i < len;) {
    char_at.push_back(i);
    i += utf8_len(static_cast<unsigned char>(text[i]));
  }
  size_t nchars = char_at.size();
  char_at.push_back(len);

  std::vector<StyleState> style(nchars);
  bool styled = false;
  const uint8_t *p = data + 2 + len;
  const uint8_t *end = data + size;
  while (end - p >= 8) {
    uint32_t box = (static_cast<uint32_t>(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    if (box < 8 || box > static_cast<uint32_t>(end - p))
      break;
    if (memcmp(p + 4, "styl", 4) == 0 && box >= 10) {
      size_t count = (static_cast<size_t>(p[8]) << 8) | p[9];
      const uint8_t *e = p + 10;
      for (size_t k = 0; k < count && e + 12 <= p + box; k++, e += 12) {
        size_t s = (static_cast<size_t>(e[0]) << 8) | e[1];
        size_t t = (static_cast<size_t>(e[2]) << 8) | e[3];
        uint8_t flags = e[6];
        for (size_t c = s; c < t && c < nchars; c++) {
          style[c].b = flags & 1;
          style[c].i = flags & 2;
          style[c].u = flags & 4;
          styled = styled || (flags & 7);
        }
      }
    }
    p += box;
  }

  std::string raw(text, len);
  if (!styled)
    return normalize_lines(raw);
  std::string out;
  StyleState cur;
  for (size_t c = 0; c < nchars; c++) {
    transition(out, cur, style[c]);
    out.append(raw, char_at[c], char_at[c + 1] - char_at[c]);
  }
  close_all(out, cur);
  return normalize_lines(out);
}

std::string ass_dialogue_text_field(const std::string &line)
{
  size_t pos = 0;
  for (int commas = 0; commas < 8; commas++) {
    size_t c = line.find(',', pos);
    if (c == std::string::npos)
      return line;
    pos = c + 1;
  }
  return line.substr(pos);
}

std::string ass_text_to_cue_text(const std::string &in)
{
  std::string out;
  StyleState cur;
  for (size_t i = 0; i < in.size();) {
    char c = in[i];
    if (c == '{') {
      size_t close = in.find('}', i);
      if (close == std::string::npos) {
        out += in.substr(i);
        break;
      }
      std::string block = in.substr(i + 1, close - i - 1);
      StyleState want = cur;
      // Overrides are "\name value" runs inside the block.
      size_t k = 0;
      while ((k = block.find('\\', k)) != std::string::npos) {
        size_t next = block.find('\\', k + 1);
        std::string tag = block.substr(k + 1, next == std::string::npos ? std::string::npos : next - k - 1);
        k = next == std::string::npos ? block.size() : next;
        auto on = [&](size_t at) { return tag.size() > at && tag[at] != '0'; };
        if (tag.size() >= 3 && tag[0] == 'a' && tag[1] == 'n' && tag[2] >= '1' && tag[2] <= '9') {
          if (out.empty())
            out += "{\\an" + std::string(1, tag[2]) + "}";
        } else if (tag.size() >= 1 && tag[0] == 'i' && (tag.size() == 1 || isdigit(static_cast<unsigned char>(tag[1])))) {
          want.i = on(1);
        } else if (tag.size() >= 1 && tag[0] == 'b' && (tag.size() == 1 || isdigit(static_cast<unsigned char>(tag[1])))) {
          // \b1 or a weight (\b700); \b0 and \b400 or less are normal.
          want.b = tag.size() > 1 && atoi(tag.c_str() + 1) != 0 && (atoi(tag.c_str() + 1) == 1 || atoi(tag.c_str() + 1) > 400);
        } else if (tag.size() >= 1 && tag[0] == 'u' && (tag.size() == 1 || isdigit(static_cast<unsigned char>(tag[1])))) {
          want.u = on(1);
        } else if (tag == "r") {
          want = StyleState{};
        }
      }
      transition(out, cur, want);
      i = close + 1;
      continue;
    }
    if (c == '\\' && i + 1 < in.size()) {
      char n = in[i + 1];
      if (n == 'N' || n == 'n') {
        out += '\n';
        i += 2;
        continue;
      }
      if (n == 'h') {
        out += ' ';
        i += 2;
        continue;
      }
    }
    out += c;
    i++;
  }
  close_all(out, cur);
  return normalize_lines(out);
}

}  // namespace subs
}  // namespace maml
