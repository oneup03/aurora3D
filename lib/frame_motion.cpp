#include "frame_motion.hpp"

#ifdef AURORA_ENABLE_STEAM_FRAME

#include "logging.hpp"

#include <frame3d/frame3d.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace aurora::frame_motion {
namespace {
Module Log("aurora::frame_motion");

// Between attempts to connect while SteamVR isn't running.
constexpr auto kRetryDelay = std::chrono::seconds(5);
// Between checks that a connection is still wanted by SteamVR.
constexpr auto kPollInterval = std::chrono::seconds(1);

// Guards the three below, and every use of g_motion outside the worker.
std::mutex g_mutex;
std::condition_variable g_wake;
frame3d_motion* g_motion = nullptr; // made and destroyed by the worker only
std::thread g_worker;
bool g_started = false;
bool g_stop = false;

std::atomic<Hand> g_hand{Hand::Right};

void log_from_library(frame3d_log_level level, const char* message, void*) {
  switch (level) {
  case FRAME3D_LOG_DEBUG:
    Log.debug("{}", message);
    break;
  case FRAME3D_LOG_INFO:
    Log.info("{}", message);
    break;
  case FRAME3D_LOG_WARN:
    Log.warn("{}", message);
    break;
  default:
    Log.error("{}", message);
    break;
  }
}

frame3d_motion* connect(const bool firstAttempt) {
  frame3d_motion_config cfg;
  frame3d_motion_config_init(&cfg);
  cfg.log = log_from_library;
  // "SteamVR isn't running" is INFO: say it once, not on every retry.
  cfg.log_level = firstAttempt ? FRAME3D_LOG_INFO : FRAME3D_LOG_WARN;
  frame3d_motion* motion = frame3d_motion_create(&cfg);
  if (motion != nullptr) {
    char left[160];
    char right[160];
    const bool hasLeft = frame3d_motion_describe(motion, FRAME3D_HAND_LEFT, left, sizeof(left));
    const bool hasRight = frame3d_motion_describe(motion, FRAME3D_HAND_RIGHT, right, sizeof(right));
    Log.info("Steam Frame controller motion ready (left: {}, right: {})", hasLeft ? left : "asleep or absent",
             hasRight ? right : "asleep or absent");
  }
  return motion;
}

// Connects, then keeps asking SteamVR whether it wants the app gone: the library
// only notices that on a read, and the game reads only while something aims. A
// connection held past that request would keep SteamVR from closing.
void run() {
  bool firstAttempt = true;
  std::unique_lock lock(g_mutex);
  while (!g_stop) {
    auto wait = kPollInterval;
    if (g_motion == nullptr) {
      lock.unlock();
      frame3d_motion* motion = connect(firstAttempt);
      firstAttempt = false;
      lock.lock();
      g_motion = motion;
      if (motion == nullptr) {
        wait = kRetryDelay;
      }
    } else {
      frame3d_motion* motion = g_motion;
      lock.unlock();
      frame3d_controller_motion hands[FRAME3D_HAND_COUNT];
      const bool connected = frame3d_motion_read(motion, hands);
      lock.lock();
      if (!connected) {
        g_motion = nullptr;
        lock.unlock();
        frame3d_motion_destroy(motion);
        Log.info("Steam Frame controller motion stopped: SteamVR closed the connection");
        lock.lock();
        wait = kRetryDelay;
      }
    }
    g_wake.wait_for(lock, wait, [] { return g_stop; });
  }
}

bool read(frame3d_imu& imu) noexcept {
  const frame3d_hand hand = g_hand.load(std::memory_order_relaxed) == Hand::Left ? FRAME3D_HAND_LEFT
                                                                                 : FRAME3D_HAND_RIGHT;
  std::lock_guard lock(g_mutex);
  return g_motion != nullptr && frame3d_motion_imu(g_motion, hand, &imu);
}

bool copy(const float* values, float* data, const int n_values) noexcept {
  std::copy_n(values, std::min(n_values, 3), data);
  return true;
}
} // namespace

void set_hand(const Hand hand) noexcept { g_hand.store(hand, std::memory_order_relaxed); }

bool available() noexcept {
  if (!frame3d_runtime_available()) {
    return false;
  }
  std::lock_guard lock(g_mutex);
  if (!g_started) {
    g_started = true;
    g_stop = false;
    g_worker = std::thread(run);
  }
  return g_motion != nullptr;
}

// The gyroscope and the accelerometer are two reads of the library. It hands a
// read made within 2 ms of the previous one the same sample, so the pair PAD's
// callers make back to back is one sample.
bool gyro(float* data, const int n_values) noexcept {
  frame3d_imu imu;
  return data != nullptr && n_values > 0 && read(imu) && copy(imu.gyro, data, n_values);
}

bool accel(float* data, const int n_values) noexcept {
  frame3d_imu imu;
  return data != nullptr && n_values > 0 && read(imu) && copy(imu.accel, data, n_values);
}

void shutdown() noexcept {
  std::thread worker;
  {
    std::lock_guard lock(g_mutex);
    g_stop = true;
    worker = std::move(g_worker);
  }
  g_wake.notify_all();
  if (worker.joinable()) {
    worker.join();
  }
  frame3d_motion* motion = nullptr;
  {
    std::lock_guard lock(g_mutex);
    motion = g_motion;
    g_motion = nullptr;
    g_started = false;
  }
  frame3d_motion_destroy(motion);
}

} // namespace aurora::frame_motion

#else

namespace aurora::frame_motion {
void set_hand(Hand) noexcept {}
bool available() noexcept { return false; }
bool gyro(float*, int) noexcept { return false; }
bool accel(float*, int) noexcept { return false; }
void shutdown() noexcept {}
} // namespace aurora::frame_motion

#endif
