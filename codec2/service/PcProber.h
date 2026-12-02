/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <sys/types.h>

#include <optional>

#include "PcRenderNodes.h"

namespace android::pc {

/*
 * Asks the GPU's driver what it can do, in a process of its own. The framework waits forever for a
 * declared service that does not come up, so a driver that crashes or hangs when it is asked must not
 * take the service with it: such a component is just not listed.
 *
 * start() forks the helper and has to come before the first thread of the process. The helper forks once
 * more for each question, so one bad answer does not spoil the next.
 */
class PcProber {
public:
    static PcProber &get();

    void start();

    /* The node that runs the component at this index of listComponentFactories, or nothing. */
    std::optional<PcRenderNode> ask(size_t factory);

private:
    int mSocket = -1;
};

}  // namespace android::pc
