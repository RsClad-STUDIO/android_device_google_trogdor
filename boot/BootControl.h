/*
 * Copyright (C) 2027 RsClad-STUDIO
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/boot/BnBootControl.h>

#include <string>

namespace aidl::android::hardware::boot {

class BootControl final : public BnBootControl {
  public:
    ::ndk::ScopedAStatus getActiveBootSlot(int32_t* out) override;
    ::ndk::ScopedAStatus getCurrentSlot(int32_t* out) override;
    ::ndk::ScopedAStatus getNumberSlots(int32_t* out) override;
    ::ndk::ScopedAStatus getSnapshotMergeStatus(MergeStatus* out) override;
    ::ndk::ScopedAStatus getSuffix(int32_t slot, std::string* out) override;
    ::ndk::ScopedAStatus isSlotBootable(int32_t slot, bool* out) override;
    ::ndk::ScopedAStatus isSlotMarkedSuccessful(int32_t slot, bool* out) override;
    ::ndk::ScopedAStatus markBootSuccessful() override;
    ::ndk::ScopedAStatus setActiveBootSlot(int32_t slot) override;
    ::ndk::ScopedAStatus setSlotAsUnbootable(int32_t slot) override;
    ::ndk::ScopedAStatus setSnapshotMergeStatus(MergeStatus status) override;
};

}  // namespace aidl::android::hardware::boot
