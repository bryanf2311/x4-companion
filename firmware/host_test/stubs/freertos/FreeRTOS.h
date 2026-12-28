#pragma once
#include <Arduino.h>
#include <deque>
#include <vector>
#define pdTRUE 1
#define portMAX_DELAY 0xffffffffu
#define pdMS_TO_TICKS(x) (x)
struct QueueStub { std::mutex m; std::deque<std::vector<uint8_t>> q; size_t cap, size; };
using QueueHandle_t = QueueStub*;
using SemaphoreHandle_t = std::mutex*;
inline QueueHandle_t xQueueCreate(size_t cap, size_t size) { auto* q = new QueueStub; q->cap = cap; q->size = size; return q; }
inline int xQueueSend(QueueHandle_t q, const void* p, int) {
  std::lock_guard<std::mutex> l(q->m);
  if (q->q.size() >= q->cap) return 0;
  auto* b = static_cast<const uint8_t*>(p);
  q->q.emplace_back(b, b + q->size);
  return 1;
}
inline unsigned uxQueueMessagesWaiting(QueueHandle_t q) { std::lock_guard<std::mutex> g(q->m); return q->q.size(); }
inline int xQueueReceive(QueueHandle_t q, void* p, int) {
  std::lock_guard<std::mutex> l(q->m);
  if (q->q.empty()) return 0;
  memcpy(p, q->q.front().data(), q->size);
  q->q.pop_front();
  return 1;
}
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::mutex; }
inline void xSemaphoreTake(SemaphoreHandle_t m, uint32_t) { m->lock(); }
inline void xSemaphoreGive(SemaphoreHandle_t m) { m->unlock(); }
inline void vTaskDelay(int ms) { delay(ms); }
inline void xTaskCreatePinnedToCore(void (*f)(void*), const char*, int, void* a, int, void*, int) { std::thread(f, a).detach(); }
