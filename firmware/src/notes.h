#pragma once

// Bookmarks and highlights of each book, and the highlights still waiting to
// reach Readwise. Plain files under /books/.notes, one entry per line.

#include <stdint.h>

#include <string>
#include <vector>

namespace companion {

struct Mark {
  int spine = 0;
  uint32_t at = 0;  // characters into the chapter
  uint32_t id = 0;
  std::string text;  // the highlight, or the start of the bookmarked page
};

constexpr char kBookmarks[] = "bm";
constexpr char kHighlights[] = "hl";

std::vector<Mark> loadMarks(const char* book, const char* kind);
bool saveMarks(const char* book, const char* kind, const std::vector<Mark>& marks);

// The queue. Each entry is the JSON line the phone gets: {"t":"highlight","id":..}
bool outboxAdd(const std::string& line);
bool outboxFirst(std::string& line);  // false when nothing is waiting
void outboxRemove(uint32_t id);
int outboxCount();

}  // namespace companion
