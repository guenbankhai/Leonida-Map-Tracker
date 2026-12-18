#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include "safe_file.h"
#include "vicehook_dyn.h"

namespace lmap {

class BackgroundWriter {
public:
    using Clock = std::chrono::steady_clock;

    explicit BackgroundWriter(Clock::duration debounce = std::chrono::milliseconds(75))
        : m_debounce(debounce), m_thread([this] { run(); }) {}
    ~BackgroundWriter() { flush(); }
    BackgroundWriter(const BackgroundWriter&) = delete;
    BackgroundWriter& operator=(const BackgroundWriter&) = delete;

    using ValidatePrevious = bool (*)(const std::string&);
    bool submit(const std::filesystem::path& path, std::string text, bool backup = false,
                ValidatePrevious validatePrevious = nullptr) {
        std::lock_guard lock(m_mutex);
        if (m_stopping) return false;
        auto& job = m_pending[path];
        job = {std::move(text), backup, validatePrevious, Clock::now() + m_debounce};
        m_ready.notify_one();
        return true;
    }

    unsigned failures(const std::filesystem::path& path) {
        std::lock_guard lock(m_mutex);
        const auto entry = m_failures.find(path);
        return entry == m_failures.end() ? 0 : entry->second;
    }

    void flush() {
        {
            std::lock_guard lock(m_mutex);
            m_stopping = true;
        }
        m_ready.notify_one();
        if (m_thread.joinable()) m_thread.join();
    }

private:
    struct Job {
        std::string text;
        bool backup = false;
        ValidatePrevious validatePrevious = nullptr;
        Clock::time_point due;
    };
    void run() {
        std::unique_lock lock(m_mutex);
        while (!m_stopping || !m_pending.empty()) {
            if (m_pending.empty()) {
                m_ready.wait(lock);
                continue;
            }
            const auto entry = std::min_element(m_pending.begin(), m_pending.end(),
                [](const auto& left, const auto& right) { return left.second.due < right.second.due; });
            const auto due = entry->second.due;
            if (!m_stopping && Clock::now() < due) {
                m_ready.wait_until(lock, due);
                continue;
            }
            auto work = m_pending.extract(entry);
            lock.unlock();
            const auto& path = work.key();
            const auto& job = work.mapped();
            std::string disk;
            const auto read = readWholeFile(path, disk);
            const bool unchanged = read == FileRead::Read && disk == job.text;
            const bool backUp = job.backup && (!job.validatePrevious || (!unchanged && job.validatePrevious(disk)));
            const bool saved = read != FileRead::Locked && (unchanged || writeWholeFile(path, job.text, backUp));
            lock.lock();
            auto& failures = m_failures[path];
            if (saved) {
                failures = 0;
            } else {
                if (++failures == 1) {
                    vh::log("File writer: could not save %ls", path.c_str());
                }
                if (!m_stopping && !m_pending.contains(path)) {
                    work.mapped().due = Clock::now() + std::chrono::seconds(5);
                    m_pending.insert(std::move(work));
                }
            }
        }
    }

    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::map<std::filesystem::path, Job> m_pending;
    std::map<std::filesystem::path, unsigned> m_failures;
    bool m_stopping = false;
    const Clock::duration m_debounce;
    std::thread m_thread;
};

}  // namespace lmap
