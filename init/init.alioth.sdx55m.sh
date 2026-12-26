#!/vendor/bin/sh
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Stage SDX55M DDR training and EFS images from UFS partitions (read-only)
# before binding mhi_pci_generic. The files in /vendor/firmware_mnt/image/sdx55m
# for efs1..3 and mdmddr are dummy placeholders.
STAGE_DIR="/data/vendor/sdx55m"
mkdir -p "$STAGE_DIR"

if [ ! -s "$STAGE_DIR/mdmddr.mbn" ] && [ -e /dev/block/by-name/mdmddr ]; then
    dd if=/dev/block/by-name/mdmddr of="$STAGE_DIR/mdmddr.mbn" bs=1048576 2>/dev/null
fi
if [ ! -s "$STAGE_DIR/efs1.bin" ] && [ -e /dev/block/by-name/mdm1m9kefs1 ]; then
    dd if=/dev/block/by-name/mdm1m9kefs1 of="$STAGE_DIR/efs1.bin" bs=1048576 2>/dev/null
fi
if [ ! -s "$STAGE_DIR/efs2.bin" ] && [ -e /dev/block/by-name/mdm1m9kefs2 ]; then
    dd if=/dev/block/by-name/mdm1m9kefs2 of="$STAGE_DIR/efs2.bin" bs=1048576 2>/dev/null
fi
if [ ! -s "$STAGE_DIR/efs3.bin" ] && [ -e /dev/block/by-name/mdm1m9kefs3 ]; then
    dd if=/dev/block/by-name/mdm1m9kefs3 of="$STAGE_DIR/efs3.bin" bs=1048576 2>/dev/null
fi
chmod 0644 "$STAGE_DIR"/* 2>/dev/null

# Keep SDX55M PCIe link active (runtime suspend M3 breaks QMI over QRTR)
if [ -w /sys/bus/pci/devices/0002:01:00.0/power/control ]; then
    echo on > /sys/bus/pci/devices/0002:01:00.0/power/control
fi

# Load mhi_pci_generic now that /vendor/firmware_mnt, /data/vendor/sdx55m,
# and tqftpserv (-i 3) are ready. mhi_pci_generic is blocklisted from ueventd
# autoloading, so this is the sole bind and must not unbind mid-Sahara.
/vendor/bin/modprobe -d /vendor_dlkm/lib/modules mhi_pci_generic 2>/dev/null || true
