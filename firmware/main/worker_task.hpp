#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace watch {

enum class WorkerTask { Badge, Gallery, Standby, Weather, WeatherTest, Xiaozhi, Voice, Count };

bool start_worker_task(WorkerTask kind, const char *name, uint32_t stack_bytes, UBaseType_t priority,
                       void (*work)(void *), void *arg, BaseType_t core = tskNO_AFFINITY);
bool worker_task_pending(WorkerTask kind);
void reap_worker_tasks();

} // namespace watch
