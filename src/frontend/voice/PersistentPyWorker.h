#pragma once

// Warm/persistent Python worker for VoiceToInstrumentProcessor. Extracted
// verbatim from VoiceToInstrument.cpp; POSIX variant + Windows stub.

#include <juce_core/juce_core.h>
#include <cerrno>
#include <functional>
#include <string>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
 #include <crt_externs.h>
 #define SONORA_ENVIRON (*_NSGetEnviron())
#else
extern char** environ;
 #define SONORA_ENVIRON environ
#endif
#endif  // !_WIN32

// The warm/persistent Python worker below is a POSIX-only latency optimization
// (posix_spawn + pipes + poll). On Windows it is compiled out entirely; every job
// takes the portable juce::ChildProcess one-shot path (see processOneJob), which
// is also the macOS fallback whenever the worker fails.
#if !defined(_WIN32)

// Long-lived warm Python child. juce::ChildProcess exposes no stdin, so this is a
// minimal POSIX pipe + posix_spawn wrapper (macOS target). All methods run on the
// processor's single worker thread; only the pid is shared (via the processor's
// atomic) so requestShutdown can SIGKILL an in-flight job from another thread.
struct PersistentPyWorker {
    pid_t pid = -1;
    int toChild = -1;    // our write end -> child stdin
    int fromChild = -1;  // child stdout -> our read end
    std::string readBuf; // carry partial lines between reads

    ~PersistentPyWorker() { kill(); }

    bool spawn(const juce::File& python, const juce::File& script, const juce::File& logFile) {
        int inPipe[2] = { -1, -1 }, outPipe[2] = { -1, -1 };
        if (::pipe(inPipe) != 0) return false;
        if (::pipe(outPipe) != 0) { ::close(inPipe[0]); ::close(inPipe[1]); return false; }

        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, inPipe[0], 0);
        posix_spawn_file_actions_adddup2(&fa, outPipe[1], 1);
        // Child stderr -> append-mode log (protocol stays on stdout; Python's own
        // stdout is redirected to stderr inside cli_worker.py, so libraries that
        // print can never corrupt the protocol).
        posix_spawn_file_actions_addopen(&fa, 2, logFile.getFullPathName().toRawUTF8(),
                                         O_CREAT | O_WRONLY | O_APPEND, 0644);
        posix_spawn_file_actions_addclose(&fa, inPipe[1]);
        posix_spawn_file_actions_addclose(&fa, outPipe[0]);

        const std::string pyPath = python.getFullPathName().toStdString();
        const std::string scriptPath = script.getFullPathName().toStdString();
        char* argv[] = { const_cast<char*>(pyPath.c_str()),
                         const_cast<char*>(scriptPath.c_str()), nullptr };

        pid_t childPid = -1;
        const int rc = ::posix_spawn(&childPid, pyPath.c_str(), &fa, nullptr, argv, SONORA_ENVIRON);
        posix_spawn_file_actions_destroy(&fa);
        ::close(inPipe[0]);
        ::close(outPipe[1]);
        if (rc != 0) {
            ::close(inPipe[1]);
            ::close(outPipe[0]);
            return false;
        }
        pid = childPid;
        toChild = inPipe[1];
        fromChild = outPipe[0];
        // Don't leak our pipe ends into other children (one-shot conversions, synth
        // engines) — an inherited write end would keep readLine from ever seeing EOF.
        ::fcntl(toChild, F_SETFD, FD_CLOEXEC);
        ::fcntl(fromChild, F_SETFD, FD_CLOEXEC);
#ifdef __APPLE__
        ::fcntl(toChild, F_SETNOSIGPIPE, 1);  // dead child must not SIGPIPE the app
#endif
        return true;
    }

    bool sendLine(const std::string& line) {
        if (toChild < 0) return false;
        std::string payload = line;
        payload.push_back('\n');
        size_t off = 0;
        while (off < payload.size()) {
            const ssize_t n = ::write(toChild, payload.data() + off, payload.size() - off);
            if (n > 0) { off += static_cast<size_t>(n); continue; }
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        return true;
    }

    enum class ReadStatus { Line, Timeout, Eof, Aborted };

    // Read one '\n'-terminated line, polling every 20ms so shutdown interrupts
    // promptly — the same cadence as the one-shot subprocess wait loop.
    ReadStatus readLine(std::string& out, juce::uint32 timeoutMs,
                        const std::function<bool()>& shouldAbort) {
        if (fromChild < 0) return ReadStatus::Eof;
        const juce::uint32 startMs = juce::Time::getMillisecondCounter();
        for (;;) {
            const size_t nl = readBuf.find('\n');
            if (nl != std::string::npos) {
                out = readBuf.substr(0, nl);
                readBuf.erase(0, nl + 1);
                return ReadStatus::Line;
            }
            if (shouldAbort && shouldAbort()) return ReadStatus::Aborted;
            if (juce::Time::getMillisecondCounter() - startMs > timeoutMs) return ReadStatus::Timeout;

            struct pollfd pfd { fromChild, POLLIN, 0 };
            const int pr = ::poll(&pfd, 1, 20);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return ReadStatus::Eof;
            }
            if (pr == 0) continue;
            char buf[4096];
            const ssize_t n = ::read(fromChild, buf, sizeof(buf));
            if (n > 0) { readBuf.append(buf, static_cast<size_t>(n)); continue; }
            if (n < 0 && errno == EINTR) continue;
            return ReadStatus::Eof;  // 0 = child closed stdout (exited/killed)
        }
    }

    void kill() {
        if (pid > 0) {
            ::kill(pid, SIGKILL);          // no-op if already dead (zombie holds the pid)
            int status = 0;
            ::waitpid(pid, &status, 0);    // reap; immediate after SIGKILL
            pid = -1;
        }
        if (toChild >= 0) { ::close(toChild); toChild = -1; }
        if (fromChild >= 0) { ::close(fromChild); fromChild = -1; }
        readBuf.clear();
    }
};

#endif  // !_WIN32 (PersistentPyWorker)

#if defined(_WIN32)
// Windows stub. The persistent warm worker is a POSIX-only optimization; on Windows
// persistentEnabled is forced false, so runJobViaWorker() is never called at runtime.
// This stub exists only so that shared code (runJobViaWorker) still compiles — every
// conversion takes the portable juce::ChildProcess one-shot path in processOneJob.
struct PersistentPyWorker {
    int pid = -1;
    enum class ReadStatus { Line, Timeout, Eof, Aborted };
    bool spawn(const juce::File&, const juce::File&, const juce::File&) { return false; }
    bool sendLine(const std::string&) { return false; }
    ReadStatus readLine(std::string&, juce::uint32, const std::function<bool()>&) { return ReadStatus::Eof; }
    void kill() {}
};
#endif  // _WIN32 (PersistentPyWorker stub)
