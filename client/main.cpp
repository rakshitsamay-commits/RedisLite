#include "net.hpp"
#include "protocol.hpp"
#include <iomanip>
#include <iostream>
#include <sstream>
using namespace std;
int main(int argc, char **argv) try {
  Network net;
  Socket s(socket(AF_INET, SOCK_STREAM, 0));
  auto port = argc > 2 ? number(argv[2]) : 6380;
  if (argc > 3 || port < 1 || port > 65535)
    throw invalid_argument("usage: client [IPv4 [port]]");
  auto addr = address(argc > 1 ? argv[1] : "127.0.0.1", int(port));
  if (!s.setup(false) ||
      connect(s.fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr))
    throw runtime_error("connect failed");
  string line;
  while (cout << "redisLite> " << flush, getline(cin, line)) {
    istringstream in(line);
    Args args;
    string word;
    while (in >> ws && !in.eof()) {
      if (!(in >> quoted(word))) {
        args.clear();
        break;
      }
      args.push_back(word);
    }
    if (args.empty()) {
      cerr << "Expected command with balanced quotes\n";
      continue;
    }
    auto frame = request(args);
    if (args.size() > 1024 || frame.size() > maxFrame) {
      cerr << "Request too large\n";
      continue;
    }
    for (size_t i = 0; i < frame.size();) {
      auto n = send(s.fd, frame.data() + i, int(frame.size() - i), 0);
      if (n <= 0)
        return 1;
      i += n;
    }
    string data, result;
    while (!response(data, result)) {
      char buf[8192];
      auto n = recv(s.fd, buf, sizeof buf, 0);
      if (n <= 0 || data.size() + size_t(n) > 8 * maxFrame)
        throw runtime_error("connection lost or reply too large");
      data.append(buf, size_t(n));
    }
    cout << result << endl;
    if (args.size() == 1 && commandName(args[0]) == "QUIT")
      break;
  }
} catch (exception &e) {
  cerr << e.what() << endl;
  return 1;
}
