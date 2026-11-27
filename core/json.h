// Minimal JSON reader and string escaping (enough for the page's commands and the saved state).
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace passo {

struct J {
  enum T { NUL, BOOL, NUM, STR, ARR, OBJ } t = NUL;
  double n = 0;
  bool b = false;
  std::string s;
  std::vector<J> a;
  std::vector<std::pair<std::string, J>> o;

  const J& operator[](const char* k) const {
    static const J none;
    if (t == OBJ) for (auto& kv : o) if (kv.first == k) return kv.second;
    return none;
  }
  const J& operator[](size_t i) const {
    static const J none;
    return t == ARR && i < a.size() ? a[i] : none;
  }
  bool has(const char* k) const { return (*this)[k].t != NUL; }
  int i(int def = 0) const { return t == NUM ? (int)(n < 0 ? n - 0.5 : n + 0.5) : t == BOOL ? (int)b : def; }
  double d(double def = 0) const { return t == NUM ? n : def; }
  std::string str(const std::string& def = "") const { return t == STR ? s : def; }
  size_t size() const { return t == ARR ? a.size() : 0; }
};

class JsonParser {
 public:
  explicit JsonParser(const std::string& src) : p_(src.c_str()), e_(src.c_str() + src.size()) {}
  bool parse(J& out) {
    ws();
    if (!value(out, 0)) return false;
    ws();
    return p_ == e_;
  }

 private:
  const char* p_;
  const char* e_;
  void ws() { while (p_ < e_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) p_++; }
  bool lit(const char* w) {
    size_t n = std::strlen(w);
    if ((size_t)(e_ - p_) < n || std::strncmp(p_, w, n)) return false;
    p_ += n;
    return true;
  }
  static void utf8(std::string& s, unsigned c) {
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | (c >> 6)); s += (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { s += (char)(0xE0 | (c >> 12)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    else { s += (char)(0xF0 | (c >> 18)); s += (char)(0x80 | ((c >> 12) & 63)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
  }
  bool hex4(unsigned& c) {
    if (e_ - p_ < 4) return false;
    c = 0;
    for (int i = 0; i < 4; i++) {
      char h = *p_++;
      c <<= 4;
      if (h >= '0' && h <= '9') c |= h - '0';
      else if (h >= 'a' && h <= 'f') c |= h - 'a' + 10;
      else if (h >= 'A' && h <= 'F') c |= h - 'A' + 10;
      else return false;
    }
    return true;
  }
  bool string(std::string& s) {
    if (p_ >= e_ || *p_ != '"') return false;
    p_++;
    while (p_ < e_ && *p_ != '"') {
      char c = *p_++;
      if (c != '\\') { s += c; continue; }
      if (p_ >= e_) return false;
      char x = *p_++;
      switch (x) {
        case 'n': s += '\n'; break;
        case 't': s += '\t'; break;
        case 'r': s += '\r'; break;
        case 'b': s += '\b'; break;
        case 'f': s += '\f'; break;
        case 'u': {
          unsigned c1;
          if (!hex4(c1)) return false;
          if (c1 >= 0xD800 && c1 < 0xDC00 && e_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
            p_ += 2;
            unsigned c2;
            if (!hex4(c2)) return false;
            c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
          }
          utf8(s, c1);
          break;
        }
        default: s += x;
      }
    }
    if (p_ >= e_) return false;
    p_++;
    return true;
  }
  bool value(J& v, int depth) {
    if (depth > 64 || p_ >= e_) return false;
    char c = *p_;
    if (c == '{') {
      v.t = J::OBJ;
      p_++;
      ws();
      if (p_ < e_ && *p_ == '}') { p_++; return true; }
      for (;;) {
        ws();
        std::string k;
        if (!string(k)) return false;
        ws();
        if (p_ >= e_ || *p_++ != ':') return false;
        ws();
        J x;
        if (!value(x, depth + 1)) return false;
        v.o.emplace_back(std::move(k), std::move(x));
        ws();
        if (p_ < e_ && *p_ == ',') { p_++; continue; }
        if (p_ < e_ && *p_ == '}') { p_++; return true; }
        return false;
      }
    }
    if (c == '[') {
      v.t = J::ARR;
      p_++;
      ws();
      if (p_ < e_ && *p_ == ']') { p_++; return true; }
      for (;;) {
        ws();
        J x;
        if (!value(x, depth + 1)) return false;
        v.a.push_back(std::move(x));
        ws();
        if (p_ < e_ && *p_ == ',') { p_++; continue; }
        if (p_ < e_ && *p_ == ']') { p_++; return true; }
        return false;
      }
    }
    if (c == '"') { v.t = J::STR; return string(v.s); }
    if (lit("true")) { v.t = J::BOOL; v.b = true; return true; }
    if (lit("false")) { v.t = J::BOOL; v.b = false; return true; }
    if (lit("null")) { v.t = J::NUL; return true; }
    char* end = nullptr;
    std::string num;
    while (p_ < e_ && (std::strchr("+-.eE", *p_) || (*p_ >= '0' && *p_ <= '9'))) num += *p_++;
    if (num.empty()) return false;
    v.t = J::NUM;
    v.n = std::strtod(num.c_str(), &end);
    return end && *end == 0;
  }
};

inline bool parseJson(const std::string& s, J& out) { return JsonParser(s).parse(out); }

inline std::string jsonStr(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
  }
  return o + "\"";
}

}  // namespace passo
