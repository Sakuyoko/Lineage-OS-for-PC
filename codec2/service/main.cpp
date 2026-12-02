/*
 * Copyright (C) 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.media.c2-service.pc"

#include <signal.h>

#include <string>

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <codec2/aidl/ComponentStore.h>
#include <minijail.h>

#include "PcComponentStore.h"
#include "PcProber.h"

namespace {

// The absolute on-device path of the prebuilt_etc "android.hardware.media.c2-pc-seccomp_policy".
constexpr char kBaseSeccompPolicyPath[] =
        "/vendor/etc/seccomp_policy/android.hardware.media.c2-pc-seccomp_policy";

// More syscalls can be allowed in this file. It does not exist by default.
constexpr char kExtSeccompPolicyPath[] =
        "/vendor/etc/seccomp_policy/android.hardware.media.c2-pc-extended-seccomp_policy";

// A blocking call on one codec must not block the others.
constexpr int kThreadCount = 8;

// An instance of its own: the framework lists every declared one, so this never replaces another store.
constexpr char kInstance[] = "pc";

// How many times the service started since the boot. Only a crash (or the allocator's) makes it more than
// one, and what crashes is a driver: after a few the components go away, so videos play in software
// until the next boot instead of failing one after the other.
constexpr char kStartsProperty[] = "vendor.pc.hwvideo.starts";
constexpr int kMaxStarts = 4;

bool countStart() {
    const int starts = android::base::GetIntProperty(kStartsProperty, 0) + 1;
    android::base::SetProperty(kStartsProperty, std::to_string(starts));
    if (starts <= kMaxStarts) return true;
    LOG(ERROR) << "Started " << starts << " times since the boot: no hardware video until the next";
    return false;
}

}  // namespace

int main() {
    using namespace ::aidl::android::hardware::media::c2;

    signal(SIGPIPE, SIG_IGN);
    const bool isEnabled = countStart();
    // Before the first thread, and before the system call filter, which it does not need.
    android::pc::PcProber::get().start();
    android::SetUpMinijail(kBaseSeccompPolicyPath, kExtSeccompPolicyPath);
    ABinderProcess_setThreadPoolMaxThreadCount(kThreadCount);
    ABinderProcess_startThreadPool();

    // The GPU is looked at when the framework first asks for the components (PcComponentStore), so
    // a PC without a decoder costs the boot nothing and the service stays up, with an empty list: the
    // framework waits forever for a declared service that is not there.
    std::shared_ptr<IComponentStore> store = ::ndk::SharedRefBase::make<utils::ComponentStore>(
            std::make_shared<android::pc::PcComponentStore>(isEnabled));
    const std::string name = std::string(IComponentStore::descriptor) + "/" + kInstance;
    if (AServiceManager_addService(store->asBinder().get(), name.c_str()) != EX_NONE) {
        LOG(ERROR) << "Cannot register " << name;
        return 1;
    }
    LOG(INFO) << "Codec2 store registered as " << name;
    ABinderProcess_joinThreadPool();
    return 0;
}
