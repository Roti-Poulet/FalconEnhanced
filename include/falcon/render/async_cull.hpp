#pragma once

// Off-thread culling: entity and particle bounds are tested against the view frustum on a worker thread while the frame thread draws
// the terrain, and the result is taken back before the bounds are drawn. The tests are the same as the ones the frame thread did (and
// still does when FALCON_NO_ASYNC_CULL is set or the worker is busy), so the picture is the same with and without the worker.

#include "falcon/render/camera.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace falcon {

// The planes of `frustum`, with each plane moved `blocks` further out (so near-camera things behind the view are still kept) and
// normalized, so a point is inside when a*x + b*y + c*z + d >= 0. The planes of extractFrustum are not normalized.
[[nodiscard]] inline Frustum pushedOutFrustum(const Frustum& frustum, float blocks) {
    Frustum out = frustum;
    for (auto& plane : out.planes) {
        const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
        if (length <= 0.0f) continue;
        const float inv = 1.0f / length;
        for (int i = 0; i < 4; ++i) plane[static_cast<std::size_t>(i)] *= inv;
        plane[3] += blocks;
    }
    return out;
}

// True if the sphere (in the camera-relative space the world is drawn in) is not wholly outside the frustum. `frustum` should be
// normalized (pushedOutFrustum with 0 blocks does that).
[[nodiscard]] inline bool frustumContainsSphere(const Frustum& frustum, float x, float y, float z, float radius) {
    for (const auto& p : frustum.planes) {
        if (p[0] * x + p[1] * y + p[2] * z + p[3] < -radius) return false;
    }
    return true;
}

// One worker thread for short culling jobs. start() hands it a job if it is idle; wait() blocks until the running job is done (and
// does nothing when idle). A job may read data owned by the caller that the caller leaves alone until wait() returns.
class CullWorker {
public:
    CullWorker();
    ~CullWorker();
    CullWorker(const CullWorker&) = delete;
    CullWorker& operator=(const CullWorker&) = delete;
    // Starts `job` on the worker. False when the previous job is still running (the caller then falls back to doing the work itself).
    bool start(std::function<void()> job);
    // Waits for the running job to finish.
    void wait();
    [[nodiscard]] bool busy() const;
    // Stops the worker for good (it is also stopped by the destructor).
    void stop();

private:
    void loop();
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::function<void()> job_;
    bool running_ = false;
    bool stopping_ = false;
    // Declared last, and only started in the constructor body: the thread uses every member above, so they must all be built
    // before it runs (members are built in declaration order, and a started thread does not wait for the rest of the constructor).
    std::thread thread_;
};

}  // namespace falcon
