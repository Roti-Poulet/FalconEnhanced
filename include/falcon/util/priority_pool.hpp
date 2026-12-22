#pragma once

#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/platform/system_info.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace falcon {

// A few worker threads that always run the waiting job with the smallest priority number first (for world
// streaming: priority is the distance to the player, so the nearest chunks are made first). Jobs report their
// results themselves (typically into a mutex-protected list the main thread drains); the pool has no futures.
// Destroying the pool finishes the jobs that are running and drops the ones still waiting.
//
// All the threads it will ever use are made at the start, but only the first `active` of them take jobs (setActive changes that): the rest sleep. So the world can be made by
// most of the PC while it loads, and by about half of it once it is being played. The threads run at below-normal priority, so the frame thread keeps its core either way.
class PriorityPool {
public:
    explicit PriorityPool(unsigned threads) : active_(std::max(1u, threads)) {
        for (unsigned i = 0; i < std::max(1u, threads); ++i) workers_.emplace_back([this, i] { run(i); });
    }
    ~PriorityPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_all();
        for (std::thread& worker : workers_) worker.join();
    }
    PriorityPool(const PriorityPool&) = delete;
    PriorityPool& operator=(const PriorityPool&) = delete;

    void submit(float priority, std::function<void()> job) { push(Task{priority, 0, std::move(job), 0, 0, 0.0f, false}); }
    // A job about a place (chunk x, z) seen from (fromX, fromZ): priority = squared distance + bias, worked out again by reprioritize().
    void submitAt(int x, int z, int fromX, int fromZ, float bias, std::function<void()> job) {
        push(Task{distance(x, z, fromX, fromZ) + bias, 0, std::move(job), x, z, bias, true});
    }
    // The player moved: the jobs that wait at a place are sorted by where the player is now, not by where the player was when they were asked for.
    void reprioritize(int fromX, int fromZ) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Task> tasks;
        tasks.reserve(queue_.size());
        while (!queue_.empty()) {
            tasks.push_back(std::move(const_cast<Task&>(queue_.top())));
            queue_.pop();
        }
        for (Task& task : tasks) {
            if (task.placed) task.priority = distance(task.x, task.z, fromX, fromZ) + task.bias;
        }
        queue_ = std::priority_queue<Task>(std::less<Task>(), std::move(tasks));
    }
    // Drops every job that has not started yet.
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_ = {};
    }
    // Blocks until no job is waiting and none is running (after clear(): what was started has finished).
    void waitIdle() {
        std::unique_lock<std::mutex> lock(mutex_);
        idle_.wait(lock, [this] { return queue_.empty() && running_ == 0; });
    }
    [[nodiscard]] std::size_t waiting() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }
    [[nodiscard]] unsigned threadCount() const { return static_cast<unsigned>(workers_.size()); }
    // How many of the threads take jobs (1 .. threadCount()). A thread that is in the middle of a job finishes it first.
    void setActive(unsigned active) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_ = std::clamp(active, 1u, threadCount());
        }
        wake_.notify_all();
    }
    [[nodiscard]] unsigned activeCount() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_;
    }

private:
    struct Task {
        float priority;
        std::uint64_t order;  // first come, first served among equals
        std::function<void()> job;
        int x, z;  // the place, when `placed`
        float bias;
        bool placed;
        bool operator<(const Task& other) const {  // std::priority_queue keeps the greatest first, so invert
            return priority != other.priority ? priority > other.priority : order > other.order;
        }
    };

    static float distance(int x, int z, int fromX, int fromZ) {
        const float dx = static_cast<float>(x - fromX), dz = static_cast<float>(z - fromZ);
        return dx * dx + dz * dz;
    }
    void push(Task task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            task.order = next_++;
            queue_.push(std::move(task));
        }
        wake_.notify_one();
    }

    void run(unsigned index) {
        falcon::profiler::registerThread("worker");  // (does nothing unless FALCON_SAMPLE is set)
        lowerCurrentThreadPriority();
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [this, index] { return stopping_ || (index < active_ && !queue_.empty()); });
                if (stopping_) return;
                task = std::move(const_cast<Task&>(queue_.top()));
                queue_.pop();
                ++running_;
            }
            task.job();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                --running_;
            }
            idle_.notify_all();
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    unsigned running_ = 0;  // jobs being run (under mutex_)
    std::priority_queue<Task> queue_;
    std::vector<std::thread> workers_;
    std::uint64_t next_ = 0;
    unsigned active_ = 1;  // (under mutex_)
    bool stopping_ = false;
};

}  // namespace falcon
