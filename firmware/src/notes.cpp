#include "notes.h"

#include <Arduino.h>
#include <SDCardManager.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace companion {
namespace {

constexpr char kDir[] = "/books/.notes";
constexpr char kOutbox[] = "/books/.notes/outbox";

std::string readAll(const char* path) {
  std::string out;
  FsFile f = SdMan.open(path, O_RDONLY);
  if (!f) return out;
  char buf[256];
  int n;
  while (out.size() < 256 * 1024 && (n = f.read(buf, sizeof buf)) > 0) out.append(buf, n);
  f.close();
  return out;
}

// Written beside the target and renamed, so a cut-off write keeps the old file.
bool writeAll(const char* path, const std::string& data) {
  SdMan.ensureDirectoryExists(kDir);
  const std::string temp = std::string(path) + ".new";
  FsFile f = SdMan.open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC);
  if (!f) return false;
  const bool ok = f.write(data.data(), data.size()) == data.size();
  f.close();
  if (!ok) {
    SdMan.remove(temp.c_str());
    return false;
  }
  SdMan.remove(path);
  return SdMan.rename(temp.c_str(), path);
}

std::vector<std::string> lines(const std::string& all) {
  std::vector<std::string> out;
  for (size_t at = 0; at < all.size();) {
    size_t end = all.find('\n', at);
    if (end == std::string::npos) end = all.size();
    if (end > at) out.push_back(all.substr(at, end - at));
    at = end + 1;
  }
  return out;
}

std::string marksPath(const char* book, const char* kind) { return std::string(kDir) + "/" + book + "." + kind; }

uint32_t idOf(const std::string& line) {
  const size_t at = line.find("\"id\":");
  return at == std::string::npos ? 0 : static_cast<uint32_t>(strtoul(line.c_str() + at + 5, nullptr, 10));
}

}  // namespace

std::vector<Mark> loadMarks(const char* book, const char* kind) {
  std::vector<Mark> out;
  for (const std::string& line : lines(readAll(marksPath(book, kind).c_str()))) {
    Mark m;
    unsigned long at = 0, id = 0;
    int used = 0;
    if (sscanf(line.c_str(), "%d\t%lu\t%lu\t%n", &m.spine, &at, &id, &used) < 3 || used == 0) continue;
    m.at = at;
    m.id = id;
    m.text = line.substr(used);
    out.push_back(m);
  }
  return out;
}

bool saveMarks(const char* book, const char* kind, const std::vector<Mark>& marks) {
  const std::string path = marksPath(book, kind);
  if (marks.empty()) {
    SdMan.remove(path.c_str());
    return true;
  }
  std::string all;
  for (const Mark& m : marks) {
    char head[48];
    snprintf(head, sizeof head, "%d\t%lu\t%lu\t", m.spine, static_cast<unsigned long>(m.at),
             static_cast<unsigned long>(m.id));
    all += head;
    for (char c : m.text) all += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    all += '\n';
  }
  return writeAll(path.c_str(), all);
}

bool outboxAdd(const std::string& line) {
  std::string all = readAll(kOutbox);
  all += line;
  if (all.back() != '\n') all += '\n';
  return writeAll(kOutbox, all);
}

bool outboxFirst(std::string& line) {
  const std::vector<std::string> waiting = lines(readAll(kOutbox));
  if (waiting.empty()) return false;
  line = waiting.front() + "\n";
  return true;
}

void outboxRemove(uint32_t id) {
  std::string all;
  bool found = false;
  for (const std::string& line : lines(readAll(kOutbox))) {
    if (idOf(line) == id) found = true;
    else all += line + "\n";
  }
  if (!found) return;
  if (all.empty()) SdMan.remove(kOutbox);
  else writeAll(kOutbox, all);
}

int outboxCount() { return static_cast<int>(lines(readAll(kOutbox)).size()); }

}  // namespace companion
