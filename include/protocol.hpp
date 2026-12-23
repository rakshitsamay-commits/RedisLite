#pragma once
#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
using Args = std::vector<std::string>;
using Number = std::int64_t;
constexpr size_t maxFrame = 1048576;
inline Number number(std::string_view s) {
  Number n = 0;
  auto result = std::from_chars(s.data(), s.data() + s.size(), n);
  if (result.ec != std::errc{} || result.ptr != s.data() + s.size())
    throw std::invalid_argument("invalid integer");
  return n;
}
std::string bulk(const std::string &);
std::string request(const Args &);
std::string integer(Number);
size_t parse(std::string_view, Args &);
size_t response(std::string_view, std::string &, unsigned depth = 0);
std::string commandName(std::string cmd);
