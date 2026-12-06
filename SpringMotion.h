#pragma once
#include <windows.h>
#include <cmath>

struct SpringMotion {
    double start = 0, destination = 0, velocity = 0;
    ULONGLONG began = 0, duration = 0;

    bool active(ULONGLONG now) const { return now - began < duration; }
    double at(ULONGLONG now) const {
        if (!active(now))
            return destination;
        const auto elapsed = static_cast<double>(now - began) / duration;
        const auto distance = start - destination;
        const auto momentum = (velocity * duration + 6.5 * distance) / 9.0;
        return destination + std::exp(-6.5 * elapsed) *
            (distance * std::cos(9.0 * elapsed) + momentum * std::sin(9.0 * elapsed));
    }
    void retarget(double value, ULONGLONG now, ULONGLONG time) {
        if (value != destination) {
            // Carry the current velocity into the next damped spring.
            const double current = at(now);
            const double speed = active(now) ? at(now + 1) - current : 0;
            *this = {current, value, speed, now, time};
        }
    }
};
