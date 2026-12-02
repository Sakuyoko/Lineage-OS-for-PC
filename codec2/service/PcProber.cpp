/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "PcProber"
#include <log/log.h>

#include "PcProber.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "PcComponentFactory.h"

namespace android::pc {

namespace {

// A driver starts in a few tens of milliseconds.
constexpr int kAnswerTimeoutMs = 5000;
// The helper answers even when the probe dies: this is only for a helper that died itself.
constexpr int kHelperTimeoutMs = kAnswerTimeoutMs + 2000;

// What crosses the sockets: the same program on both sides.
struct Answer {
    bool isFound = false;
    char path[32] = {};
    PcNodeCaps caps;
};

bool isReadable(int fd, int timeoutMs) {
    pollfd waiting = {.fd = fd, .events = POLLIN};
    return TEMP_FAILURE_RETRY(poll(&waiting, 1, timeoutMs)) == 1 && (waiting.revents & POLLIN) != 0;
}

template <typename T>
bool readAll(int fd, T *out) {
    return TEMP_FAILURE_RETRY(read(fd, out, sizeof(T))) == static_cast<ssize_t>(sizeof(T));
}

template <typename T>
bool writeAll(int fd, const T &value) {
    return TEMP_FAILURE_RETRY(write(fd, &value, sizeof(T))) == static_cast<ssize_t>(sizeof(T));
}

Answer probe(size_t index) {
    const PcComponentFactoryList &factories = listComponentFactories();
    Answer answer;
    if (index >= factories.size()) return answer;
    const PcComponentFactory &factory = *factories[index];
    const std::optional<PcRenderNode> node =
            findRenderNode([&factory](const char *path) { return factory.probe(path); });
    if (!node || node->path.size() >= sizeof(answer.path)) return answer;
    answer.isFound = true;
    strlcpy(answer.path, node->path.c_str(), sizeof(answer.path));
    answer.caps = node->caps;
    return answer;
}

// The probe in a child: what it wrote, or nothing found when it died or took too long.
Answer probeInChild(size_t index) {
    int ends[2];
    if (pipe(ends) != 0) return {};
    const pid_t child = fork();
    if (child == 0) {
        close(ends[0]);
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        _exit(writeAll(ends[1], probe(index)) ? 0 : 1);
    }
    close(ends[1]);
    Answer answer;
    const bool isAnswered =
            child > 0 && isReadable(ends[0], kAnswerTimeoutMs) && readAll(ends[0], &answer);
    close(ends[0]);
    if (child > 0) {
        if (!isAnswered) kill(child, SIGKILL);
        TEMP_FAILURE_RETRY(waitpid(child, nullptr, 0));
    }
    if (!isAnswered) ALOGE("the driver did not answer about component %zu: it is not listed", index);
    return isAnswered ? answer : Answer{};
}

[[noreturn]] void runHelper(int socket) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    size_t index = 0;
    while (readAll(socket, &index) && writeAll(socket, probeInChild(index))) {
    }
    _exit(0);
}

}  // namespace

PcProber &PcProber::get() {
    static PcProber prober;
    return prober;
}

void PcProber::start() {
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ends) != 0) {
        ALOGE("no socket for the helper: %s", strerror(errno));
        return;
    }
    const pid_t helper = fork();
    if (helper == 0) {
        close(ends[0]);
        runHelper(ends[1]);
    }
    close(ends[1]);
    mSocket = helper > 0 ? ends[0] : -1;
}

std::optional<PcRenderNode> PcProber::ask(size_t factory) {
    Answer answer;
    const bool isAnswered = mSocket >= 0 && writeAll(mSocket, factory) &&
                            isReadable(mSocket, kHelperTimeoutMs) && readAll(mSocket, &answer);
    if (!isAnswered || !answer.isFound) return std::nullopt;
    answer.path[sizeof(answer.path) - 1] = 0;
    return PcRenderNode{answer.path, answer.caps};
}

}  // namespace android::pc
