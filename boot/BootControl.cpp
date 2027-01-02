/*
 * Copyright (C) 2027 RsClad-STUDIO
 * SPDX-License-Identifier: Apache-2.0
 */

#include "BootControl.h"

#include <string>

namespace aidl::android::hardware::boot {
namespace {

constexpr int32_t kOnlySlot = 0;
constexpr char kOnlySuffix[] = "_a";

ndk::ScopedAStatus InvalidSlot(int32_t slot) {
    return ndk::ScopedAStatus::fromServiceSpecificErrorWithMessage(
            IBootControl::INVALID_SLOT, ("Unsupported slot " + std::to_string(slot)).c_str());
}

ndk::ScopedAStatus UnsupportedOperation(const char* message) {
    return ndk::ScopedAStatus::fromServiceSpecificErrorWithMessage(
            IBootControl::COMMAND_FAILED, message);
}

bool IsOnlySlot(int32_t slot) {
    return slot == kOnlySlot;
}

}  // namespace

ndk::ScopedAStatus BootControl::getActiveBootSlot(int32_t* out) {
    *out = kOnlySlot;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::getCurrentSlot(int32_t* out) {
    *out = kOnlySlot;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::getNumberSlots(int32_t* out) {
    *out = 1;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::getSnapshotMergeStatus(MergeStatus* out) {
    *out = MergeStatus::NONE;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::getSuffix(int32_t slot, std::string* out) {
    if (!IsOnlySlot(slot)) {
        out->clear();
        return ndk::ScopedAStatus::ok();
    }
    *out = kOnlySuffix;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::isSlotBootable(int32_t slot, bool* out) {
    if (!IsOnlySlot(slot)) return InvalidSlot(slot);
    *out = true;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::isSlotMarkedSuccessful(int32_t slot, bool* out) {
    if (!IsOnlySlot(slot)) return InvalidSlot(slot);
    *out = true;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::markBootSuccessful() {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::setActiveBootSlot(int32_t slot) {
    if (!IsOnlySlot(slot)) return InvalidSlot(slot);
    // There is no alternate slot or bootloader slot metadata on this product.
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BootControl::setSlotAsUnbootable(int32_t slot) {
    if (!IsOnlySlot(slot)) return InvalidSlot(slot);
    // Never let userspace disable the only bootable kernel partition.
    return UnsupportedOperation("The single Trogdor boot slot cannot be marked unbootable");
}

ndk::ScopedAStatus BootControl::setSnapshotMergeStatus(MergeStatus status) {
    if (status != MergeStatus::NONE) {
        return UnsupportedOperation("Virtual A/B snapshot merge is disabled on Trogdor");
    }
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::boot
