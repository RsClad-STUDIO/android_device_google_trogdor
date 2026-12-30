#!/usr/bin/env bash
#
# Apply the Trogdor Android 17 camera support patch series to external/libcamera.
#
# The patch series is based on YAJATapps/android_external_libcamera commit:
# 793e81e7733acb008e1e96ca67d95f1bcc7a6bf6
#
# Run from an Android source tree after repo sync:
#   bash device/google/trogdor/scripts/apply_libcamera_patches.sh
#
set -euo pipefail

readonly EXPECTED_LIBCAMERA_COMMIT="793e81e7733acb008e1e96ca67d95f1bcc7a6bf6"
readonly DEVICE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
readonly PATCH_DIR="${DEVICE_DIR}/diffs/external/libcamera"

ANDROID_TOP="${ANDROID_BUILD_TOP:-}"
if [[ -z "${ANDROID_TOP}" ]]; then
    search_dir="${DEVICE_DIR}"
    while [[ "${search_dir}" != "/" ]]; do
        if [[ -d "${search_dir}/.repo" ]]; then
            ANDROID_TOP="${search_dir}"
            break
        fi
        search_dir="$(dirname "${search_dir}")"
    done
fi

if [[ -z "${ANDROID_TOP}" ]]; then
    echo "ERROR: Android source root not found. Set ANDROID_BUILD_TOP." >&2
    exit 1
fi

LIBCAMERA_DIR="${LIBCAMERA_DIR:-${ANDROID_TOP}/external/libcamera}"
if [[ ! -d "${LIBCAMERA_DIR}" ]]; then
    echo "ERROR: libcamera checkout not found: ${LIBCAMERA_DIR}" >&2
    exit 1
fi

actual_commit="$(git -C "${LIBCAMERA_DIR}" rev-parse HEAD 2>/dev/null)" || {
    echo "ERROR: not a Git checkout: ${LIBCAMERA_DIR}" >&2
    exit 1
}
if [[ "${actual_commit}" != "${EXPECTED_LIBCAMERA_COMMIT}" ]]; then
    echo "ERROR: unsupported libcamera revision." >&2
    echo "Expected: ${EXPECTED_LIBCAMERA_COMMIT}" >&2
    echo "Actual:   ${actual_commit}" >&2
    echo "Do not apply this patch series to a different libcamera revision." >&2
    exit 1
fi

patches=(
    "0001-android-build-camss-and-softisp.patch"
    "0002-android-deliver-softisp-preview-and-stills.patch"
    "0003-simple-support-trogdor-ov-sensors.patch"
    "0004-android-hal-fix-libcamera-0.8-configure-and-flush.patch"
    "0005-android-advertise-24fps-for-sub-30fps-sensors.patch"
    "0006-android-skip-inexact-derived-resolutions.patch"
)

for patch_name in "${patches[@]}"; do
    if [[ ! -f "${PATCH_DIR}/${patch_name}" ]]; then
        echo "ERROR: patch file missing: ${PATCH_DIR}/${patch_name}" >&2
        exit 1
    fi
done

already_applied=0
for patch_name in "${patches[@]}"; do
    if git -C "${LIBCAMERA_DIR}" apply --reverse --check "${PATCH_DIR}/${patch_name}" >/dev/null 2>&1; then
        already_applied=$((already_applied + 1))
    fi
done

if [[ "${already_applied}" -eq "${#patches[@]}" ]]; then
    echo "Camera patch series is already fully applied."
    exit 0
fi
if [[ "${already_applied}" -ne 0 ]]; then
    echo "ERROR: partial camera patch series detected (${already_applied}/${#patches[@]})." >&2
    echo "No files were changed. Restore a clean libcamera checkout before retrying." >&2
    exit 1
fi

applied_patches=()
rollback_applied() {
    local rollback_failed=0
    local i
    for ((i=${#applied_patches[@]} - 1; i >= 0; i--)); do
        if ! git -C "${LIBCAMERA_DIR}" apply --reverse "${PATCH_DIR}/${applied_patches[i]}"; then
            rollback_failed=1
        fi
    done
    return "${rollback_failed}"
}

for patch_name in "${patches[@]}"; do
    patch_file="${PATCH_DIR}/${patch_name}"
    if ! git -C "${LIBCAMERA_DIR}" apply --check "${patch_file}"; then
        echo "ERROR: patch check failed: ${patch_name}" >&2
        if ! rollback_applied; then
            echo "ERROR: rollback was incomplete; inspect ${LIBCAMERA_DIR} immediately." >&2
        fi
        exit 1
    fi
    if ! git -C "${LIBCAMERA_DIR}" apply "${patch_file}"; then
        echo "ERROR: patch application failed: ${patch_name}" >&2
        if ! rollback_applied; then
            echo "ERROR: rollback was incomplete; inspect ${LIBCAMERA_DIR} immediately." >&2
        fi
        exit 1
    fi
    applied_patches+=("${patch_name}")
    echo "Applied: ${patch_name}"
done

echo "All ${#patches[@]} camera patches applied to ${LIBCAMERA_DIR}."
echo "The libcamera checkout now has local modifications; do not run repo sync on it until they are preserved."
