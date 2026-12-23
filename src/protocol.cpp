#include "protocol.hpp"
using namespace std;
string bulk(const string &s) {
  return "$" + to_string(s.size()) + "\r\n" + s + "\r\n";
}
string request(const Args &a) {
  string r = "*" + to_string(a.size()) + "\r\n";
  for (auto &s : a)
    r += bulk(s);
  return r;
}
string integer(Number n) { return ":" + to_string(n) + "\r\n"; }
namespace {
struct Partial {};
struct Reader {
  string_view s;
  size_t pos = 0;
  void expect(bool ok) {
    if (!ok)
      throw invalid_argument("bad frame");
  }
  char type() {
    if (pos == s.size())
      throw Partial{};
    return s[pos++];
  }
  string_view line() {
    auto i = s.find("\r\n", pos);
    if (i == s.npos)
      throw Partial{};
    auto v = s.substr(pos, i - pos);
    pos = i + 2;
    return v;
  }
  Number requestLength() {
    auto text = line();
    // Signed command arguments are legal, signed RESP lengths are not.
    expect(!text.empty() && text.front() != '-');
    return number(text);
  }
  string data(Number n) {
    expect(n >= 0 && n <= Number(maxFrame));
    size_t len = size_t(n);
    if (s.size() - pos < len + 2)
      throw Partial{};
    expect(s.substr(pos + len, 2) == "\r\n");
    auto v = s.substr(pos, len);
    pos += len + 2;
    return string(v);
  }
};
} // namespace
size_t parse(string_view s, Args &a) {
  Reader r{s};
  a.clear();
  try {
    r.expect(r.type() == '*');
    auto count = r.requestLength();
    r.expect(count > 0 && count <= 1024);
    while (count--) {
      r.expect(r.type() == '$');
      auto n = r.requestLength();
      // Reject an impossible frame without waiting for its declared body.
      r.expect(n <= Number(maxFrame) &&
               r.pos + size_t(n) + 2 + 6 * size_t(count) <= maxFrame);
      a.push_back(r.data(n));
    }
    r.expect(r.pos <= maxFrame);
    return r.pos;
  } catch (Partial &) {
    r.expect(s.size() < maxFrame);
    return 0;
  }
}
size_t response(string_view s, string &out, unsigned depth) {
  Reader r{s};
  r.expect(depth < 3);
  try {
    char t = r.type();
    auto h = r.line();
    string result;
    if (t == '*') {
      auto n = number(h);
      r.expect(n >= 0 && n <= 1024);
      while (n--) {
        string item;
        auto used = response(s.substr(r.pos), item, depth + 1);
        if (!used)
          return 0;
        r.pos += used;
        result += item + "\n";
      }
    } else if (t == '$') {
      auto n = number(h);
      result = n == -1 ? "(nil)" : r.data(n);
    } else {
      r.expect(t == '+' || t == '-' || t == ':');
      result = string(h);
    }
    out = move(result);
    return r.pos;
  } catch (Partial &) {
    return 0;
  }
}
std::string commandName(std::string cmd) {
  for (char &c : cmd)
    if (c >= 'a' && c <= 'z')
      c = char(c - 32);
  return cmd;
}
