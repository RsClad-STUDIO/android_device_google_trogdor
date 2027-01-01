#!/system/bin/sh
#
# Userdata expander for Google Trogdor
# Expands partition 5 (userdata) to claim 100% of the drive capacity.
#

set -eu

# Require /metadata to be an actual writable block-backed mount before
# opening logs or creating the GPT recovery backup. Otherwise a directory on
# the temporary root filesystem could make the backup disappear after reboot.
META_MOUNT_LINE=$(awk '$2 == "/metadata" { print; exit }' /proc/mounts)
[ -n "$META_MOUNT_LINE" ] || exit 1
META_DEV=$(echo "$META_MOUNT_LINE" | awk '{print $1}')
META_DEV=$(readlink -f "$META_DEV" 2>/dev/null || true)
META_OPTS=$(echo "$META_MOUNT_LINE" | awk '{print $4}')
[ -b "$META_DEV" ] || exit 1
case ",$META_OPTS," in
    *,rw,*) ;;
    *) exit 1 ;;
esac

LOG_FILE="/metadata/expand_userdata.log"
exec >> "$LOG_FILE" 2>&1

log() {
    echo "[expand_userdata] $*"
    echo "[expand_userdata] $*" > /dev/kmsg 2>/dev/null || true
}

fail() {
    log "ERROR: $*"
    exit 1
}

log "Started at $(date)"

# 1. Determine the root disk and userdata partition.
DISK=""
PART=""
USERDATA_DEV=""

if [ -n "$META_DEV" ] && [ -b "$META_DEV" ]; then
    META_BASE=$(basename "$META_DEV")
    case "$META_BASE" in
        mmcblk*p*|nvme*p*)
            DISK="/dev/block/${META_BASE%p*}"
            USERDATA_DEV="${DISK}p5"
            PART="5"
            ;;
        sd[a-z][0-9]*)
            DISK="/dev/block/$(echo "$META_BASE" | sed -E 's/[0-9]+$//')"
            USERDATA_DEV="${DISK}5"
            PART="5"
            ;;
    esac
fi

# Fallback: resolve the userdata by-name link, but accept only partition 5.
if [ -z "$USERDATA_DEV" ] || [ ! -b "$USERDATA_DEV" ]; then
    for i in 1 2 3 4 5; do
        USERDATA_DEV=$(readlink -f /dev/block/by-name/userdata 2>/dev/null || true)
        if [ -n "$USERDATA_DEV" ] && [ -b "$USERDATA_DEV" ]; then
            break
        fi
        sleep 0.5
    done
fi

if [ -n "$USERDATA_DEV" ] && [ -b "$USERDATA_DEV" ]; then
    DEV_BASE=$(basename "$USERDATA_DEV")
    case "$DEV_BASE" in
        mmcblk*p5|nvme*p5)
            FALLBACK_DISK="/dev/block/${DEV_BASE%p5}"
            FALLBACK_PART="5"
            ;;
        sd[a-z]5)
            FALLBACK_DISK="/dev/block/${DEV_BASE%5}"
            FALLBACK_PART="5"
            ;;
        *)
            fail "Resolved userdata device is not partition 5: $USERDATA_DEV"
            ;;
    esac

    if [ -n "$DISK" ]; then
        META_DISK_REAL=$(readlink -f "$DISK" 2>/dev/null || true)
        USERDATA_DISK_REAL=$(readlink -f "$FALLBACK_DISK" 2>/dev/null || true)
        [ -n "$META_DISK_REAL" ] && [ "$META_DISK_REAL" = "$USERDATA_DISK_REAL" ] || fail "Metadata and userdata resolve to different parent disks"
    else
        fail "Unable to derive the metadata parent disk safely from $META_DEV"
    fi
fi

log "Detected DISK=$DISK, PART=$PART, USERDATA_DEV=$USERDATA_DEV"

[ "$PART" = "5" ] || fail "Expected userdata partition 5, got: $PART"
[ -n "$DISK" ] && [ -b "$DISK" ] || fail "Parent disk was not detected"
[ -n "$USERDATA_DEV" ] && [ -b "$USERDATA_DEV" ] || fail "Userdata block device was not detected"
[ -d "/sys/class/block/$(basename "$DISK")" ] || fail "Parent disk sysfs entry is missing"
[ -d "/sys/class/block/$(basename "$USERDATA_DEV")" ] || fail "Userdata sysfs entry is missing"

DISK_NAME=$(basename "$DISK")
USERDATA_NAME=$(basename "$USERDATA_DEV")

CURR_PART_SECTORS=$(cat "/sys/class/block/${USERDATA_NAME}/size" 2>/dev/null || true)
TOTAL_DISK_SECTORS=$(cat "/sys/class/block/${DISK_NAME}/size" 2>/dev/null || true)
START_SECTOR=$(cat "/sys/class/block/${USERDATA_NAME}/start" 2>/dev/null || true)

case "$CURR_PART_SECTORS:$TOTAL_DISK_SECTORS:$START_SECTOR" in
    *[!0-9:]*|::*|:*|*:)
        fail "Invalid partition geometry: current=$CURR_PART_SECTORS total=$TOTAL_DISK_SECTORS start=$START_SECTOR"
        ;;
esac

[ "$CURR_PART_SECTORS" -gt 0 ] || fail "Current userdata partition size is zero"
[ "$TOTAL_DISK_SECTORS" -gt 0 ] || fail "Disk size is zero"
[ "$START_SECTOR" -gt 0 ] || fail "Userdata start sector is invalid"
[ "$START_SECTOR" -lt "$TOTAL_DISK_SECTORS" ] || fail "Userdata starts beyond the end of the disk"

log "CURR_PART_SECTORS=$CURR_PART_SECTORS, TOTAL_DISK_SECTORS=$TOTAL_DISK_SECTORS, START_SECTOR=$START_SECTOR"

# Do not resize a mounted filesystem.
if grep -F " $USERDATA_DEV " /proc/mounts >/dev/null 2>&1; then
    fail "Userdata filesystem is mounted; refusing offline resize"
fi

# Determine filesystem type before changing the partition table.
[ -x /system/bin/blkid ] || fail "blkid is unavailable; cannot safely identify userdata filesystem"
FS_TYPE=$(/system/bin/blkid -s TYPE -o value "$USERDATA_DEV" 2>/dev/null || true)
case "$FS_TYPE" in
    f2fs)
        RESIZE_TOOL="/system/bin/resize.f2fs"
        ;;
    ext4)
        RESIZE_TOOL="/system/bin/resize2fs"
        ;;
    *)
        fail "Unsupported or undetected userdata filesystem type: $FS_TYPE"
        ;;
esac
[ -x "$RESIZE_TOOL" ] || fail "Required filesystem resize tool is unavailable: $RESIZE_TOOL"
log "Detected userdata filesystem: $FS_TYPE"

# A successful expansion is recorded on the persistent metadata partition.
# Match the partition identity and geometry so a replaced/resized disk is not
# incorrectly treated as already processed.
PART_INFO=$(/system/bin/sgdisk --info="$PART" "$DISK" 2>/dev/null) || fail "Unable to read userdata GPT entry"
PARTUUID=$(echo "$PART_INFO" | grep -i "Partition unique GUID" | awk '{print $NF}')
[ -n "$PARTUUID" ] || fail "Unable to read userdata PARTUUID"

MARKER="/metadata/expand_userdata.done"
EXPECTED_MARKER="v1|$PARTUUID|$CURR_PART_SECTORS|$TOTAL_DISK_SECTORS|$START_SECTOR|$FS_TYPE"
if [ -f "$MARKER" ]; then
    CURRENT_MARKER=$(cat "$MARKER" 2>/dev/null || true)
    if [ "$CURRENT_MARKER" = "$EXPECTED_MARKER" ]; then
        log "Expansion already completed for this userdata partition and geometry; skipping."
        exit 0
    fi
    log "Completion marker does not match current disk geometry; revalidating and continuing."
fi

# Check whether the partition already reaches the end of the disk.
TARGET_MIN_SECTORS=$(( TOTAL_DISK_SECTORS - START_SECTOR - 8192 ))
[ "$TARGET_MIN_SECTORS" -gt 0 ] || fail "Disk is too small for the current userdata start sector"

if [ "$CURR_PART_SECTORS" -lt "$TARGET_MIN_SECTORS" ]; then
    log "Expanding userdata from $CURR_PART_SECTORS to fill disk ($TOTAL_DISK_SECTORS total sectors)..."

    # Preserve the original GPT before the first on-disk mutation. sgdisk writes
    # the backup and primary GPT structures in sequence, not as one atomic
    # transaction; this file provides a recovery source if a write is interrupted.
    GPT_BACKUP="/metadata/expand_userdata_gpt_$(date +%Y%m%d_%H%M%S).bin"
    [ ! -e "$GPT_BACKUP" ] || fail "GPT backup path already exists: $GPT_BACKUP"
    umask 077
    [ -x /vendor/bin/gpt_backup_verify ] || fail "gpt_backup_verify is unavailable; refusing to modify partition table"
    log "Saving original GPT to $GPT_BACKUP..."
    /system/bin/sgdisk --backup="$GPT_BACKUP" "$DISK" || fail "Unable to save original GPT backup; refusing to modify partition table"
    [ -s "$GPT_BACKUP" ] || fail "GPT backup file is missing or empty; refusing to modify partition table"
    /vendor/bin/gpt_backup_verify "$GPT_BACKUP" || fail "GPT backup integrity verification failed; refusing to modify partition table"
    [ -x /system/bin/fsync ] || fail "fsync is unavailable; cannot guarantee GPT backup durability"
    /system/bin/fsync "$GPT_BACKUP" /metadata || fail "Unable to flush GPT backup file and metadata directory"
    log "Original GPT backup verified and synced ($(wc -c < "$GPT_BACKUP") bytes)"

    # 2. Relocate secondary GPT header to the physical end of the disk.
    log "Running sgdisk --move-second-header $DISK..."
    /system/bin/sgdisk --move-second-header "$DISK"

    # 3. Preserve the existing PARTUUID. Do not recreate the partition if it
    # cannot be read, because changing it can break by-name references.
    PART_INFO=$(/system/bin/sgdisk --info="$PART" "$DISK" 2>/dev/null) || fail "Unable to read userdata GPT entry"
    PARTUUID=$(echo "$PART_INFO" | grep -i "Partition unique GUID" | awk '{print $NF}')
    [ -n "$PARTUUID" ] || fail "Unable to read userdata PARTUUID; refusing to recreate partition"

    # 4. Recreate partition 5 with its original start sector and preserved GUID.
    log "Recreating partition $PART: start=$START_SECTOR, end=0..."
    /system/bin/sgdisk \
        --delete="$PART" \
        --new="${PART}:${START_SECTOR}:0" \
        --partition-guid="${PART}:${PARTUUID}" \
        --change-name="${PART}:userdata" \
        "$DISK"

    # 5. Verify the GPT structure and preserve the original partition identity.
    /system/bin/sgdisk --verify "$DISK" || fail "Updated GPT verification failed"
    PART_INFO=$(/system/bin/sgdisk --info="$PART" "$DISK" 2>/dev/null) || fail "Unable to verify updated userdata GPT entry"
    UPDATED_START_SECTOR=$(echo "$PART_INFO" | grep -i "First sector" | awk '{print $3}')
    UPDATED_PARTUUID=$(echo "$PART_INFO" | grep -i "Partition unique GUID" | awk '{print $NF}')
    END_SECTOR=$(echo "$PART_INFO" | grep -i "Last sector" | awk '{print $3}')
    [ "$UPDATED_START_SECTOR" = "$START_SECTOR" ] || fail "Userdata start sector changed: expected=$START_SECTOR actual=$UPDATED_START_SECTOR"
    [ "$UPDATED_PARTUUID" = "$PARTUUID" ] || fail "Userdata PARTUUID changed: expected=$PARTUUID actual=$UPDATED_PARTUUID"
    case "$END_SECTOR" in
        ''|*[!0-9]*) fail "Invalid userdata GPT end sector: $END_SECTOR" ;;
    esac
    [ "$END_SECTOR" -gt "$START_SECTOR" ] || fail "Updated userdata GPT end sector is invalid"

    NEW_SECTORS=$(( END_SECTOR - START_SECTOR + 1 ))
    [ "$NEW_SECTORS" -gt "$CURR_PART_SECTORS" ] || fail "Updated userdata GPT partition did not grow"
    [ "$NEW_SECTORS" -ge "$TARGET_MIN_SECTORS" ] || fail "Updated userdata GPT partition is still undersized: $NEW_SECTORS sectors"
    START_BYTES=$(( START_SECTOR * 512 ))
    LENGTH_BYTES=$(( NEW_SECTORS * 512 ))

    # 6. Update the live kernel partition size. Failure is fatal; never run
    # filesystem resize against a stale kernel partition geometry.
    [ -x /vendor/bin/blkpg_resize ] || fail "blkpg_resize is unavailable; kernel partition geometry cannot be updated"
    log "Calling blkpg_resize $DISK $PART $START_BYTES $LENGTH_BYTES..."
    /vendor/bin/blkpg_resize "$DISK" "$PART" "$START_BYTES" "$LENGTH_BYTES"

    sleep 0.5
    LIVE_PART_SECTORS=$(cat "/sys/class/block/${USERDATA_NAME}/size" 2>/dev/null || true)
    case "$LIVE_PART_SECTORS" in
        ''|*[!0-9]*) fail "Unable to verify live userdata partition size after BLKPG resize" ;;
    esac
    [ "$LIVE_PART_SECTORS" -ge "$TARGET_MIN_SECTORS" ] || fail "Kernel still reports an undersized userdata partition: $LIVE_PART_SECTORS sectors"
    log "Kernel userdata partition size updated: $LIVE_PART_SECTORS sectors"
else
    log "GPT userdata partition already reaches the disk end; checking filesystem expansion only."
fi

# 7. Expand the detected filesystem. The command must succeed before reporting
# completion. This runs before /data is mounted during post-fs.
log "Resizing $FS_TYPE filesystem on $USERDATA_DEV..."
case "$FS_TYPE" in
    f2fs)
        echo y | /system/bin/resize.f2fs "$USERDATA_DEV"
        ;;
    ext4)
        /system/bin/resize2fs "$USERDATA_DEV"
        ;;
esac

# Record completion only after the filesystem resize succeeded and the
# kernel reports the expected final partition geometry. A failed or
# interrupted expansion must be retried on the next boot.
FINAL_PART_SECTORS=$(cat "/sys/class/block/\${USERDATA_NAME}/size" 2>/dev/null || true)
FINAL_TOTAL_SECTORS=$(cat "/sys/class/block/\${DISK_NAME}/size" 2>/dev/null || true)
case "$FINAL_PART_SECTORS:$FINAL_TOTAL_SECTORS" in
    *[!0-9:]*|::*|:*|*:*)
        fail "Invalid final partition geometry: userdata=$FINAL_PART_SECTORS disk=$FINAL_TOTAL_SECTORS"
        ;;
esac
[ "$FINAL_PART_SECTORS" -ge "$TARGET_MIN_SECTORS" ] || fail "Final userdata partition remains undersized"
[ "$FINAL_TOTAL_SECTORS" = "$TOTAL_DISK_SECTORS" ] || fail "Disk geometry changed during expansion"

FINAL_MARKER="v1|$PARTUUID|$FINAL_PART_SECTORS|$FINAL_TOTAL_SECTORS|$START_SECTOR|$FS_TYPE"
MARKER_TMP="\${MARKER}.tmp.$"
[ ! -e "$MARKER_TMP" ] || fail "Temporary completion marker already exists: $MARKER_TMP"
umask 077
printf '%s\n' "$FINAL_MARKER" > "$MARKER_TMP" || fail "Unable to write completion marker"
[ -x /system/bin/fsync ] || fail "fsync is unavailable; cannot guarantee completion marker durability"
/system/bin/fsync "$MARKER_TMP" /metadata || fail "Unable to flush completion marker"
mv "$MARKER_TMP" "$MARKER" || fail "Unable to atomically publish completion marker"
/system/bin/fsync /metadata || fail "Unable to flush metadata directory after publishing completion marker"

log "Userdata expansion completed successfully at $(date); completion marker saved."
exit 0
