/*
 * Copyright (C) 2027 RsClad-STUDIO
 * SPDX-License-Identifier: Apache-2.0
 */

#include "BootControl.h"

#include <cstdlib>
#include <string>

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

using aidl::android::hardware::boot::BootControl;
using aidl::android::hardware::boot::IBootControl;

int main(int, char* argv[]) {
    android::base::InitLogging(argv, android::base::KernelLogger);
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto service = ndk::SharedRefBase::make<BootControl>();
    const std::string instance = std::string(IBootControl::descriptor) + "/default";
    const binder_status_t status =
            AServiceManager_addService(service->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to register " << instance << ": " << status;

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
