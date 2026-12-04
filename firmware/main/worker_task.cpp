#include "worker_task.hpp"

#include <array>
#include <atomic>
#include <mutex>

#include "esp_heap_caps.h"
#include "freertos/task.h"

namespace watch {
namespace {

struct Worker {
    std::mutex mutex;
    TaskHandle_t task = nullptr;
    void (*work)(void *) = nullptr;
    void *arg = nullptr;
    std::atomic_bool finished{false};

    void reap()
    {
        if (!task || !finished.load() || eTaskGetState(task) != eSuspended) return;
        // The worker has dropped all job ownership. Deleting it from an existing
        // task avoids the extra internal stack IDF needs for self-deletion.
        // The suspend check also ensures the worker has left the other core's stack.
        vTaskDeleteWithCaps(task);
        task = nullptr;
    }
};

std::array<Worker, static_cast<size_t>(WorkerTask::Count)> workers;

} // namespace

bool start_worker_task(WorkerTask kind, const char *name, uint32_t stack_bytes, UBaseType_t priority,
                       void (*work)(void *), void *arg, BaseType_t core)
{
    auto &worker = workers[static_cast<size_t>(kind)];
    std::lock_guard lock(worker.mutex);
    worker.reap();
    if (worker.task) return false;
    worker.work = work;
    worker.arg = arg;
    worker.finished.store(false);
    TaskHandle_t task = nullptr;
    if (xTaskCreatePinnedToCoreWithCaps([](void *context) {
            auto &worker = *static_cast<Worker *>(context);
            worker.work(worker.arg);
            worker.finished.store(true);
            vTaskSuspend(nullptr);
        }, name, stack_bytes, &worker, priority, &task, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return false;
    }
    worker.task = task;
    return true;
}

bool worker_task_pending(WorkerTask kind)
{
    auto &worker = workers[static_cast<size_t>(kind)];
    std::lock_guard lock(worker.mutex);
    worker.reap();
    return worker.task != nullptr;
}

void reap_worker_tasks()
{
    for (auto &worker : workers) {
        std::lock_guard lock(worker.mutex);
        worker.reap();
    }
}

} // namespace watch
