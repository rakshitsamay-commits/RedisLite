#include "net.hpp"
#include <cerrno>
#include <csignal>
#include <stdexcept>
Network::Network() {
#ifdef _WIN32
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data))
    throw std::runtime_error("Winsock");
#else
  std::signal(SIGPIPE, SIG_IGN);
#endif
}
Network::~Network() {
#ifdef _WIN32
  WSACleanup();
#endif
}
Socket::~Socket() {
  if (fd == invalid)
    return;
#ifdef _WIN32
  closesocket(fd);
#else
  close(fd);
#endif
}
bool Socket::setup(bool nonblock) {
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char *>(&one),
             sizeof one);
#ifdef _WIN32
  DWORD timeout = 10000;
  u_long flag = 1;
  if (nonblock)
    return ioctlsocket(fd, FIONBIO, &flag) == 0;
#else
  timeval timeout{10, 0};
  if (nonblock)
    return fcntl(fd, F_SETFL, O_NONBLOCK) == 0;
#endif
  return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<char *>(&timeout), sizeof timeout) == 0 &&
         setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                    reinterpret_cast<char *>(&timeout), sizeof timeout) == 0;
}
bool retryable() {
#ifdef _WIN32
  return WSAGetLastError() == WSAEWOULDBLOCK;
#else
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}
sockaddr_in address(const std::string &host, int port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<unsigned short>(port));
  if (port < 1 || port > 65535 ||
      inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1)
    throw std::invalid_argument("invalid IPv4 or port");
  return a;
}
