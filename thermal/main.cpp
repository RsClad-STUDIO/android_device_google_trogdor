/*
 * Copyright (C) 2027 The RsClad-STUDIO Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Thermal.h"

#include <android-base/logging.h>

#include <cstdlib>
#include <string>
#include <android/binder_manager.h>
#include <android/binder_process.h>

using aidl::android::hardware::thermal::impl::trogdor::Thermal;

int main() {
    // The HAL is low-volume; keep the Binder pool single-threaded.
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto thermal = ndk::SharedRefBase::make<Thermal>();
    const std::string instance = std::string(Thermal::descriptor) + "/default";
    const binder_status_t status =
            AServiceManager_addService(thermal->asBinder().get(), instance.c_str());
    if (status != STATUS_OK) {
        LOG(FATAL) << "Failed to register Thermal HAL: " << status;
        return EXIT_FAILURE;
    }

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
