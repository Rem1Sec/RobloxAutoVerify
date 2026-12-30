#pragma once

#include <mutex>
#include <string>
#include <utility>

enum class AppPhase {
    Searching,
    Detected,
    Holding,
    Full,
    Done,
};

struct AppStatus {
    AppPhase phase = AppPhase::Searching;
    std::wstring headline = L"Waiting for verification";
    std::wstring detail = L"Watching for the Security prompt. I'll press the button the moment it appears.";
    float fill = 0.0f;
};

class StatusBoard {
public:
    bool Set(AppStatus next) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (status_.phase == next.phase && status_.headline == next.headline &&
            status_.detail == next.detail && status_.fill == next.fill) {
            return false;
        }
        status_ = std::move(next);
        return true;
    }

    AppStatus Get() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }

private:
    mutable std::mutex mutex_;
    AppStatus status_;
};
