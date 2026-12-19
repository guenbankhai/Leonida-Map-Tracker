#pragma once
#include <windows.h>
#include <cstdio>

namespace lmap {

// One copy of the mod at a time in the game: two would draw twice and write the same files over each
// other. ViceHook's plugin reload loads a new copy while the thread of the old one is still running,
// and two map plugins may have been copied side by side. The newest takes over, once the other is done.
class SingleInstance {
public:
    ~SingleInstance() { release(); }

    // False while another copy is at work.
    bool claim() {
        if (m_mutex) return true;
        wchar_t name[64];
        const HANDLE h = CreateMutexW(nullptr, FALSE, objectName(L"run", name));
        if (!h) return false;
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(h);
            return false;
        }
        m_stop = CreateEventW(nullptr, TRUE, FALSE, objectName(L"stop", name));
        if (m_stop) ResetEvent(m_stop);
        m_mutex = h;
        return true;
    }

    static void askOtherToStop() {
        wchar_t name[64];
        if (const HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, objectName(L"stop", name))) {
            SetEvent(h);
            CloseHandle(h);
        }
    }

    bool stopAsked() const { return m_stop && WaitForSingleObject(m_stop, 0) == WAIT_OBJECT_0; }

    // Only once this copy writes and draws nothing any more
    void release() {
        if (m_stop) CloseHandle(m_stop);
        if (m_mutex) CloseHandle(m_mutex);
        m_stop = m_mutex = nullptr;
    }

private:
    static const wchar_t* objectName(const wchar_t* what, wchar_t (&out)[64]) {
        std::swprintf(out, 64, L"Local\\BlipMap-%lu-%ls", GetCurrentProcessId(), what);
        return out;
    }

    HANDLE m_mutex = nullptr;
    HANDLE m_stop = nullptr;
};

}  // namespace lmap
