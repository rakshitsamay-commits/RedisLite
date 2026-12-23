#include "journal.hpp"
#include <filesystem>
#include <fstream>
#include <memory>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
using namespace std;
namespace fs = std::filesystem;
namespace {
void check(bool ok) {
  if (!ok)
    throw runtime_error("AOF I/O or integrity failure");
}
string word(uint32_t v) {
  string s;
  for (int i = 0; i < 4; i++) {
    s += char(v & 255);
    v >>= 8;
  }
  return s;
}
uint32_t take(string_view &s) {
  check(s.size() >= 4);
  uint32_t v = 0;
  for (int i = 3; i >= 0; i--)
    v = v * 256 + static_cast<unsigned char>(s[i]);
  s.remove_prefix(4);
  return v;
}
uint32_t digest(string_view s) {
  uint32_t h = 2166136261u;
  for (unsigned char c : s)
    h = (h ^ c) * 16777619u;
  return h;
}
constexpr size_t maxRecord = 128u * 1024 * 1024;
#ifndef _WIN32
void syncDirectory(const string &path) {
  int fd = open(fs::path(path).parent_path().c_str(), O_RDONLY | O_DIRECTORY);
  check(fd >= 0);
  int rc = fsync(fd);
  int closed = close(fd);
  check(rc == 0 && closed == 0);
}
#endif
void flushFile(FILE *f) { check(fflush(f) == 0 && !ferror(f)); }
void syncFile(FILE *f) {
  flushFile(f);
#ifdef _WIN32
  check(_commit(_fileno(f)) == 0);
#else
  check(fsync(fileno(f)) == 0);
#endif
}
void record(FILE *f, const Batch &b) {
  string body;
  // Victim keys also count toward the on-disk format limit. Reject a
  // too-large transaction before touching the stream or failing the server.
  auto field = [&](const string &s) {
    if (s.size() > maxRecord - 4 || body.size() > maxRecord - 4 - s.size())
      throw invalid_argument("AOF record too large");
    body += word(uint32_t(s.size()));
    body += s;
  };
  for (auto &c : b) {
    field(to_string(c.deadline));
    field(c.key);
    field(c.value);
  }
  auto n = uint32_t(body.size());
  auto header = word(n) + word(~n) + word(digest(body));
  check(fwrite(header.data(), 1, 12, f) == 12 &&
        fwrite(body.data(), 1, n, f) == n && !ferror(f));
}
Batch decode(string_view s) {
  Batch b;
  auto field = [&] {
    auto n = take(s);
    check(n <= s.size());
    string v(s.substr(0, n));
    s.remove_prefix(n);
    return v;
  };
  while (!s.empty()) {
    auto d = number(field());
    check(d >= -2);
    b.push_back({field(), field(), d});
  }
  return b;
}
} // namespace
Journal::Journal(string dir, string policy)
    : path(dir + "/store.aof"), mode(policy) {
  if (mode == "off")
    return;
  fs::create_directories(dir);
  auto name = path + ".lock";
#ifdef _WIN32
  auto handle = CreateFileA(name.c_str(), GENERIC_WRITE, 0, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  check(handle != INVALID_HANDLE_VALUE);
  lockId = reinterpret_cast<intptr_t>(handle);
#else
  int fd = open(name.c_str(), O_CREAT | O_RDWR, 0600);
  check(fd >= 0);
  if (flock(fd, LOCK_EX | LOCK_NB)) {
    close(fd);
    check(false);
  }
  lockId = fd;
#endif
}
Journal::~Journal() {
  if (file && fclose(file))
    perror("AOF close");
  if (mode == "off")
    return;
#ifdef _WIN32
  CloseHandle(reinterpret_cast<HANDLE>(lockId));
#else
  close(int(lockId));
#endif
}
void Journal::openAppend() {
  file = fopen(path.c_str(), "ab");
  check(file != nullptr);
}
void Journal::replay(const function<void(const Batch &)> &apply) {
  if (mode == "off")
    return;
  bool existing = fs::exists(path);
  if (existing) {
    ifstream in(path, ios::binary);
    check(bool(in));
    auto end = fs::file_size(path);
    uintmax_t good = 0;
    while (end - good >= 12) {
      char header[12];
      check(bool(in.read(header, 12)));
      string_view h(header, 12);
      auto n = take(h);
      check(n && n <= maxRecord && take(h) == ~n);
      auto hash = take(h);
      if (end - good - 12 < n)
        break;
      string body(n, 0);
      check(bool(in.read(body.data(), n)));
      check(hash == digest(body));
      apply(decode(body));
      good += 12 + n;
    }
    in.close();
    if (good < end) {
      fprintf(stderr, "level=warn event=truncated_tail\n");
      fs::resize_file(path, good);
    }
  }
  openAppend();
#ifndef _WIN32
  if (mode == "durable")
    syncDirectory(path);
#endif
}
void Journal::append(const Batch &b) {
  if (!file)
    return;
  record(file, b);
  if (mode == "durable")
    syncFile(file);
}
void Journal::flush(bool durable) {
  if (file) {
    if (durable)
      syncFile(file);
    else
      flushFile(file);
  }
}
void Journal::rewrite(
    const function<void(const function<void(Change)> &)> &visit) {
  if (!file)
    return;
  auto tmp = path + ".tmp";
  // Never truncate a stale staging inode. It could alias the live AOF
  // or a backup. Detach only the reserved file name, then create exclusively.
  auto status = fs::symlink_status(tmp);
  if (fs::exists(status)) {
    check(fs::is_regular_file(status) || fs::is_symlink(status));
    check(fs::remove(tmp));
  }
  unique_ptr<FILE, decltype(&fclose)> out(fopen(tmp.c_str(), "wbx"), fclose);
  check(bool(out));
  visit([&](Change c) { record(out.get(), {move(c)}); });
  syncFile(out.get());
  check(fclose(out.release()) == 0);
  auto old = file;
  file = nullptr;
  check(fclose(old) == 0);
#ifdef _WIN32
  check(MoveFileExA(tmp.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0);
#else
  check(rename(tmp.c_str(), path.c_str()) == 0);
  syncDirectory(path);
#endif
  openAppend();
}
