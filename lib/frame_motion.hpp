#pragma once

// The Steam Frame's hand controllers as a gamepad's motion sensors.
//
// Steam Input hands a flat game a gamepad without a gyroscope, so on the Frame
// PADGetSensorData has nothing to read. Frame-3D-Lib reads the controllers'
// motion as SteamVR tracks them instead, in SDL's axes and units, and PAD serves
// that to a pad that has no sensors of its own (see pad.cpp).
//
// Connecting to SteamVR takes tens of milliseconds, so a helper thread does it:
// available() starts the thread and answers for what exists right now. SteamVR is
// never started for this; the thread retries until it is running. Builds without
// Frame-3D-Lib get functions that answer false.

namespace aurora::frame_motion {

enum class Hand { Left, Right };

// Which controller gyro() and accel() read. Any thread.
void set_hand(Hand hand) noexcept;

// A connection to SteamVR exists. Its controllers may still be asleep, in which
// case gyro() and accel() return false until they wake.
bool available() noexcept;

// SDL_SENSOR_GYRO (rad/s) and SDL_SENSOR_ACCEL (m/s^2) of the chosen hand: up to
// three values. False, with data untouched, while that hand has no tracked
// controller or there is no connection.
bool gyro(float* data, int n_values) noexcept;
bool accel(float* data, int n_values) noexcept;

void shutdown() noexcept;

} // namespace aurora::frame_motion
