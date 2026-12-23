#pragma once
#include <string>
#include <utility>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using Handle = SOCKET;
constexpr auto invalid = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using Handle = int;
constexpr auto invalid = -1;
#endif
struct Network {
  Network();
  ~Network();
};
struct Socket {
  Handle fd;
  explicit Socket(Handle h) : fd(h) {}
  Socket(Socket &&other) noexcept : fd(std::exchange(other.fd, invalid)) {}
  ~Socket();
  Socket(const Socket &) = delete;
  Socket &operator=(const Socket &) = delete;
  bool setup(bool nonblock);
};
sockaddr_in address(const std::string &, int);
bool retryable();
