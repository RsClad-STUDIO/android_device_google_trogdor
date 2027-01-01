#!/system/bin/sh
#
# Standalone LineageOS Internal Storage (eMMC / NVMe) Installer
# Designed for Google Trogdor (SC7180) Chromebooks
#
set -e

LOG_FILE="/metadata/install.log"
rm -f "$LOG_FILE" 2>/dev/null || true
touch "$LOG_FILE" 2>/dev/null || true
chmod 644 "$LOG_FILE" 2>/dev/null || true

log_msg() {
    echo "$1"
    echo "$1" >> "$LOG_FILE" 2>/dev/null || true
}

set_progress() {
    PCT="$1"
    MSG="$2"
    log_msg "$MSG"
    /system/bin/setprop vendor.installer.percent "$PCT" 2>/dev/null || true
    /system/bin/setprop vendor.installer.status "$MSG" 2>/dev/null || true
}

on_exit() {
    EXIT_CODE=$?
    if [ "$EXIT_CODE" -ne 0 ]; then
        log_msg "[-] ERROR: Installation failed with exit status $EXIT_CODE"
        /system/bin/setprop vendor.installer.state "failed" 2>/dev/null || true
    fi
}
trap on_exit EXIT

# The UI relies on this property to distinguish an active install from a
# stale/unknown state. If it cannot be published and read back, stop before
# any destructive disk operation so the UI cannot time out over a hidden run.
if ! /system/bin/setprop vendor.installer.state "running" 2>/dev/null; then
    log_msg "[-] ERROR: Cannot publish installer running state. Refusing to modify storage."
    exit 1
fi
INSTALLER_STATE=$(/system/bin/getprop vendor.installer.state 2>/dev/null || true)
if [ "$INSTALLER_STATE" != "running" ]; then
    log_msg "[-] ERROR: Installer running state did not persist (state=$INSTALLER_STATE). Refusing to modify storage."
    exit 1
fi
/system/bin/setprop vendor.installer.percent "0" 2>/dev/null || true

log_msg "============================================================"
log_msg " LineageOS Internal Storage Installer (Google Trogdor)"
log_msg "============================================================"

# 1. Identify the boot source from a mounted physical partition.
# Never guess a source disk: an incorrect fallback can make the installer
# erase the device it is currently booted from.
BOOT_DEV=""
for mount_point in /metadata /data; do
    DEV=$(grep -w "$mount_point" /proc/mounts 2>/dev/null | awk 'NR == 1 {print $1}')
    [ -n "$DEV" ] || continue
    DEV_REAL=$(readlink -f "$DEV" 2>/dev/null || true)
    [ -n "$DEV_REAL" ] && [ -b "$DEV_REAL" ] || continue
    BASE=$(basename "$DEV_REAL")
    case "$BASE" in
        mmcblk*p*|nvme*p*)
            BOOT_DEV="/dev/block/${BASE%p*}"
            ;;
        sd[a-z][0-9]*)
            BOOT_DEV="/dev/block/$(echo "$BASE" | sed -E 's/[0-9]+$//')"
            ;;
    esac
    [ -n "$BOOT_DEV" ] && break
done

if [ -z "$BOOT_DEV" ] || [ ! -b "$BOOT_DEV" ]; then
    log_msg "[-] ERROR: Cannot reliably identify the boot source disk. Refusing to install."
    exit 1
fi

BOOT_NAME=$(basename "$BOOT_DEV")
BOOT_DEV_ID=$(cat "/sys/class/block/${BOOT_NAME}/dev" 2>/dev/null || true)
[ -n "$BOOT_DEV_ID" ] || { log_msg "[-] ERROR: Boot source identity is unavailable."; exit 1; }

log_msg "[+] Boot source (Live USB): $BOOT_DEV (device id $BOOT_DEV_ID)"

# 2. Require an explicit target selected by the installer UI.
# Automatic disk selection is intentionally disabled because the next step
# destroys the target GPT.
REQ_TARGET=$(/system/bin/getprop vendor.installer.target 2>/dev/null | tr -d ' \r\n')
if [ -z "$REQ_TARGET" ] && [ -s /data/local/tmp/install_target ]; then
    REQ_TARGET=$(cat /data/local/tmp/install_target 2>/dev/null | tr -d ' \r\n')
fi
if [ -z "$REQ_TARGET" ]; then
    log_msg "[-] ERROR: No target disk was explicitly selected. Refusing to install."
    exit 1
fi

case "$REQ_TARGET" in
    /dev/block/*) CAND_DEV="$REQ_TARGET" ;;
    *) CAND_DEV="/dev/block/$REQ_TARGET" ;;
esac

CAND_NAME=$(basename "$CAND_DEV")
case "$CAND_NAME" in
    mmcblk[0-9]|mmcblk[0-9][0-9]|nvme[0-9]n[0-9]|sd[a-z])
        ;;
    *)
        log_msg "[-] ERROR: Target must be a whole eMMC, NVMe, or SD/SATA disk: $CAND_DEV"
        exit 1
        ;;
esac

if [ ! -b "$CAND_DEV" ] || [ ! -d "/sys/class/block/$CAND_NAME" ]; then
    log_msg "[-] ERROR: Requested target disk does not exist: $CAND_DEV"
    exit 1
fi

TARGET_DEV=$(readlink -f "$CAND_DEV" 2>/dev/null || true)
if [ -z "$TARGET_DEV" ] || [ ! -b "$TARGET_DEV" ]; then
    log_msg "[-] ERROR: Cannot resolve requested target disk."
    exit 1
fi

DST_NAME=$(basename "$TARGET_DEV")
DST_DEV_ID=$(cat "/sys/class/block/${DST_NAME}/dev" 2>/dev/null || true)
[ -n "$DST_DEV_ID" ] || { log_msg "[-] ERROR: Target device identity is unavailable."; exit 1; }

# All partition geometry below is expressed in 512-byte sectors. Reject
# devices with another logical sector size rather than mixing sysfs sectors
# with GPT LBAs and risking an invalid or truncated target layout.
BOOT_LOGICAL_BLOCK_SIZE=$(cat "/sys/class/block/${BOOT_NAME}/queue/logical_block_size" 2>/dev/null || true)
TARGET_LOGICAL_BLOCK_SIZE=$(cat "/sys/class/block/${DST_NAME}/queue/logical_block_size" 2>/dev/null || true)
if [ "$BOOT_LOGICAL_BLOCK_SIZE" != "512" ] || [ "$TARGET_LOGICAL_BLOCK_SIZE" != "512" ]; then
    log_msg "[-] ERROR: Unsupported logical sector size (boot=${BOOT_LOGICAL_BLOCK_SIZE:-unknown}, target=${TARGET_LOGICAL_BLOCK_SIZE:-unknown}); 512-byte logical sectors are required."
    exit 1
fi

REMOVABLE_FILE="/sys/class/block/${DST_NAME}/removable"
if [ -z "$DST_DEV_ID" ] || [ ! -r "$REMOVABLE_FILE" ]; then
    log_msg "[-] ERROR: Target identity/removable status cannot be verified."
    exit 1
fi
REMOVABLE=$(cat "$REMOVABLE_FILE" 2>/dev/null || true)
if [ "$REMOVABLE" != "0" ]; then
    log_msg "[-] ERROR: Target is removable or its internal status is unknown (removable=$REMOVABLE)."
    exit 1
fi

if [ "$DST_DEV_ID" = "$BOOT_DEV_ID" ]; then
    log_msg "[-] ERROR: Target and boot source are the same physical block device."
    exit 1
fi

# Refuse to overwrite a disk that is still backing any mounted filesystem.
# Check through sysfs slaves as well, so dm-crypt / device-mapper mounts
# backed by a target partition are detected.
block_depends_on_target() {
    CHECK_NAME="$1"
    [ "$CHECK_NAME" = "$DST_NAME" ] && return 0

    CHECK_SYS=$(readlink -f "/sys/class/block/$CHECK_NAME" 2>/dev/null || true)
    [ -n "$CHECK_SYS" ] || return 1
    CHECK_PARENT=$(basename "$(dirname "$CHECK_SYS")")
    [ "$CHECK_PARENT" = "$DST_NAME" ] && return 0

    for SLAVE_PATH in /sys/class/block/"$CHECK_NAME"/slaves/*; do
        [ -e "$SLAVE_PATH" ] || continue
        if block_depends_on_target "$(basename "$SLAVE_PATH")"; then
            return 0
        fi
    done
    return 1
}

while read -r MOUNT_SOURCE _; do
    case "$MOUNT_SOURCE" in
        /dev/*) ;;
        *) continue ;;
    esac
    MOUNT_REAL=$(readlink -f "$MOUNT_SOURCE" 2>/dev/null || true)
    [ -n "$MOUNT_REAL" ] && [ -b "$MOUNT_REAL" ] || continue
    MOUNT_NAME=$(basename "$MOUNT_REAL")
    if block_depends_on_target "$MOUNT_NAME"; then
        log_msg "[-] ERROR: Target disk is backing a mounted filesystem ($MOUNT_SOURCE). Refusing to overwrite it."
        exit 1
    fi
done < /proc/mounts

# Active swap devices also make a target disk unsafe to repartition.
while read -r SWAP_SOURCE _; do
    case "$SWAP_SOURCE" in
        Filename) continue ;;
        /dev/*) ;;
        *) continue ;;
    esac
    SWAP_REAL=$(readlink -f "$SWAP_SOURCE" 2>/dev/null || true)
    [ -n "$SWAP_REAL" ] && [ -b "$SWAP_REAL" ] || continue
    SWAP_NAME=$(basename "$SWAP_REAL")
    if block_depends_on_target "$SWAP_NAME"; then
        log_msg "[-] ERROR: Target disk is backing active swap ($SWAP_SOURCE). Refusing to overwrite it."
        exit 1
    fi
done < /proc/swaps

TOTAL_SECTORS=$(cat "/sys/class/block/${DST_NAME}/size" 2>/dev/null || true)
case "$TOTAL_SECTORS" in
    ''|*[!0-9]*)
        log_msg "[-] ERROR: Cannot read a valid target disk size."
        exit 1
        ;;
esac
TOTAL_GB=$(( TOTAL_SECTORS / 2097152 ))

log_msg "[+] Explicit target disk: $TARGET_DEV (~${TOTAL_GB} GB, ${TOTAL_SECTORS} sectors)"

if [ "$TOTAL_SECTORS" -lt 30000000 ]; then
    log_msg "[-] ERROR: Target drive size is under 15GB. Aborting."
    exit 1
fi

# 3. Determine partition paths
case "$BOOT_DEV" in
    *mmcblk*|*nvme*) SP1="${BOOT_DEV}p1"; SP2="${BOOT_DEV}p2"; SP3="${BOOT_DEV}p3"; SP4="${BOOT_DEV}p4"; SP5="${BOOT_DEV}p5" ;;
    *)               SP1="${BOOT_DEV}1";  SP2="${BOOT_DEV}2";  SP3="${BOOT_DEV}3";  SP4="${BOOT_DEV}4";  SP5="${BOOT_DEV}5" ;;
esac

case "$TARGET_DEV" in
    *mmcblk*|*nvme*) DP1="${TARGET_DEV}p1"; DP2="${TARGET_DEV}p2"; DP3="${TARGET_DEV}p3"; DP4="${TARGET_DEV}p4"; DP5="${TARGET_DEV}p5" ;;
    *)               DP1="${TARGET_DEV}1";  DP2="${TARGET_DEV}2";  DP3="${TARGET_DEV}3";  DP4="${TARGET_DEV}4";  DP5="${TARGET_DEV}5" ;;
esac

# Validate every source partition and the complete target layout before
# the first destructive command.
[ -b "$SP2" ] || { log_msg "[-] ERROR: Source kernel partition is missing: $SP2"; exit 1; }
[ -b "$SP4" ] || { log_msg "[-] ERROR: Source system container is missing: $SP4"; exit 1; }

SP2_SECTORS=$(cat "/sys/class/block/$(basename "$SP2")/size" 2>/dev/null || true)
SUPER_SECTORS=$(cat "/sys/class/block/$(basename "$SP4")/size" 2>/dev/null || true)
case "$SP2_SECTORS:$SUPER_SECTORS" in
    *[!0-9:]*|::*|:*|*:)
        log_msg "[-] ERROR: Cannot read valid source partition sizes."
        exit 1
        ;;
esac
[ "$SP2_SECTORS" -gt 0 ] || { log_msg "[-] ERROR: Source kernel partition size is zero."; exit 1; }
[ "$SUPER_SECTORS" -gt 0 ] || { log_msg "[-] ERROR: Source system container size is zero."; exit 1; }

KERN_TARGET_SECTORS=131072
if [ "$SP2_SECTORS" -gt "$KERN_TARGET_SECTORS" ]; then
    log_msg "[-] ERROR: Source kernel partition exceeds the destination KERN-A partition."
    exit 1
fi

P4_START=204800
P4_END=$(( P4_START + SUPER_SECTORS - 1 ))
P5_START=$(( P4_END + 1 ))
P5_END=$(( TOTAL_SECTORS - 34 ))
MIN_USERDATA_SECTORS=1048576
if [ "$P4_END" -ge "$P5_END" ] || [ "$P5_END" -le $(( P5_START + MIN_USERDATA_SECTORS )) ]; then
    log_msg "[-] ERROR: Target is too small for the source system container and minimum userdata partition."
    exit 1
fi

log_msg "[+] Preflight passed: source kernel=$SP2_SECTORS sectors, system=$SUPER_SECTORS sectors; target userdata starts=$P5_START ends=$P5_END."

# Validate required tools before any target partition table is changed.
for tool in /system/bin/sgdisk /system/bin/blockdev /system/bin/dd /system/bin/mke2fs /system/bin/make_f2fs; do
    [ -x "$tool" ] || { log_msg "[-] ERROR: Required installer tool is unavailable: $tool"; exit 1; }
done

set_progress 10 "Step 1/5: Partitioning internal drive ($TARGET_DEV)..."
/system/bin/sgdisk --zap-all "$TARGET_DEV" >> "$LOG_FILE" 2>&1

/system/bin/sgdisk \
    --new="1:8192:40959" --change-name="1:misc" --typecode="1:8300" \
    --new="2:40960:172031" --change-name="2:KERN-A" --typecode="2:FE3A2A5D-4F32-41A7-B725-ACCC3285A309" \
    --new="3:172032:204799" --change-name="3:metadata" --typecode="3:8300" \
    --new="4:${P4_START}:${P4_END}" --change-name="4:super" --typecode="4:8300" \
    --new="5:${P5_START}:${P5_END}" --change-name="5:userdata" --typecode="5:8300" \
    "$TARGET_DEV" >> "$LOG_FILE" 2>&1

/system/bin/sgdisk --verify "$TARGET_DEV" >> "$LOG_FILE" 2>&1

# Depthcharge kernel boot priority (Priority=15, Tries=15, Successful=1)
/system/bin/sgdisk --attributes=2:set:48 --attributes=2:set:49 --attributes=2:set:50 --attributes=2:set:51 \
                   --attributes=2:set:52 --attributes=2:set:53 --attributes=2:set:54 --attributes=2:set:55 \
                   --attributes=2:set:56 "$TARGET_DEV" >> "$LOG_FILE" 2>&1

# Do not write partition payloads through stale kernel partition mappings.
/system/bin/blockdev --rereadpt "$TARGET_DEV" >> "$LOG_FILE" 2>&1
sleep 1
for part_dev in "$DP2" "$DP3" "$DP4" "$DP5"; do
    [ -b "$part_dev" ] || { log_msg "[-] ERROR: Kernel partition node is unavailable after reread: $part_dev"; exit 1; }
done

set_progress 25 "Step 2/5: Copying ChromeOS Kernel ($SP2 -> $DP2)..."
dd if="$SP2" of="$DP2" bs=4M conv=fsync >> "$LOG_FILE" 2>&1

set_progress 35 "Step 3/5: Initializing clean metadata partition ($DP3)..."
/system/bin/mke2fs -F -q -t ext4 -b 4096 -L metadata "$DP3" >> "$LOG_FILE" 2>&1

set_progress 45 "Step 4/5: Copying Android system container (~11.6 GB)..."
dd if="$SP4" of="$DP4" bs=4M conv=fsync >> "$LOG_FILE" 2>&1 &
DD_PID=$!
DP4_NAME=$(basename "$DP4")

while kill -0 "$DD_PID" 2>/dev/null; do
    sleep 2
    if [ -f "/sys/class/block/${DP4_NAME}/stat" ]; then
        read -r _ _ _ _ _ _ WRITTEN_SECTORS _ < "/sys/class/block/${DP4_NAME}/stat" 2>/dev/null || WRITTEN_SECTORS=0
        if [ "$WRITTEN_SECTORS" -gt 0 ] && [ "$SUPER_SECTORS" -gt 0 ]; then
            PCT=$(( 45 + (WRITTEN_SECTORS * 40 / SUPER_SECTORS) ))
            [ "$PCT" -gt 84 ] && PCT=84
            /system/bin/setprop vendor.installer.percent "$PCT" 2>/dev/null || true
            MB_WRITTEN=$(( WRITTEN_SECTORS / 2048 ))
            TOTAL_MB=$(( SUPER_SECTORS / 2048 ))
            /system/bin/setprop vendor.installer.status "Copying system: ${MB_WRITTEN} MB / ${TOTAL_MB} MB..." 2>/dev/null || true
        fi
    fi
done

wait "$DD_PID"

set_progress 88 "Step 5/5: Pre-formatting userdata on internal storage ($DP5)..."
/system/bin/make_f2fs -f -q -g android -O encrypt,extra_attr,project_quota,quota,compression -l data "$DP5" >> "$LOG_FILE" 2>&1

set_progress 95 "Finalizing PMBR and syncing disks..."
# sgdisk creates the GPT protective MBR when writing the new partition table.
# Do not copy an arbitrary 16-byte source MBR partition entry over it.
sync

set_progress 100 "Installation Complete!"
/system/bin/setprop vendor.installer.state "success" 2>/dev/null

log_msg ""
log_msg "============================================================"
log_msg " [SUCCESS] LineageOS installed to internal storage!"
log_msg " 1. Power off or unplug the USB flash drive."
log_msg " 2. Boot your Chromebook normally with Ctrl + D or Ctrl + U."
log_msg "============================================================"
exit 0
