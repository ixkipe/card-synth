// Host-test shim for SD_MMC (PC unit tests only): a tiny in-memory FAT.
#pragma once
#include <Arduino.h>
#include <map>
#include <string>
#include <vector>

struct FsNode {
  bool dir = false;
  std::string data;
};
extern std::map<std::string, FsNode> g_fs;

class File {
public:
  std::string path;
  bool writing = false, isdir = false;
  size_t cursor = 0;
  std::vector<std::string> children;
  size_t child_i = 0;
  mutable char namebuf[72] = "";   // stable backing for name()

  File() {}
  explicit operator bool() const { return !path.empty(); }
  bool isDirectory() const { return isdir; }
  const char *name() const {          // Arduino API: const char*
    const auto p = path.find_last_of('/');
    snprintf(namebuf, sizeof(namebuf), "%s",
             p == std::string::npos ? path.c_str() : path.c_str() + p + 1);
    return namebuf;
  }
  int size() const {
    auto it = g_fs.find(path);
    return it == g_fs.end() ? 0 : (int)it->second.data.size();
  }
  int read(void *buf, int n) {
    auto it = g_fs.find(path);
    if (it == g_fs.end()) return 0;
    const int avail = (int)it->second.data.size() - (int)cursor;
    const int take = n < avail ? n : avail;
    memcpy(buf, it->second.data.data() + cursor, (size_t)take);
    cursor += (size_t)take;
    return take;
  }
  void append(const char *s, size_t n) { g_fs[path].data.append(s, n); }
  void print(const char *s) { append(s, strlen(s)); }
  size_t write(const void *buf, size_t n) {
    append((const char *)buf, n);
    return n;
  }
  void printf(const char *fmt, ...) {
    char tmp[1024];
    va_list ap; va_start(ap, fmt);
    const int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) append(tmp, (size_t)n);
  }
  void close() {}
  File openNextFile() {
    while (child_i < children.size()) {
      File f;
      f.path = children[child_i++];
      auto it = g_fs.find(f.path);
      f.isdir = (it != g_fs.end()) && it->second.dir;
      return f;
    }
    return File();
  }
};

class SDMMCStub {
public:
  File open(const char *p, int mode = FILE_READ, bool append = false) {
    File f;
    f.path = p;
    auto it = g_fs.find(p);
    if (it == g_fs.end()) {
      if (mode == FILE_READ) return File();          // missing
      g_fs[p] = FsNode{};                            // create
    } else if (mode == FILE_WRITE && !append) {
      it->second.data.clear();                       // truncate
    }
    if (g_fs[p].dir) {
      f.isdir = true;
      // direct children: prefix + one more segment
      const std::string prefix = std::string(p) + "/";
      for (const auto &kv : g_fs) {
        if (kv.first.compare(0, prefix.size(), prefix) != 0) continue;
        if (kv.first.find('/', prefix.size()) != std::string::npos) continue;
        f.children.push_back(kv.first);
      }
    }
    f.writing = (mode == FILE_WRITE);
    return f;
  }
  void mkdir(const char *p) { g_fs[p] = FsNode{}; g_fs[p].dir = true; }
  bool remove(const char *p) { return g_fs.erase(p) > 0; }
};
extern SDMMCStub SD_MMC;
