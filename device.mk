#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

DEVICE_PATH := device/xiaomi/alioth_mainline

# A/B (must be set before inheriting mainline/qcom-common so A/B OTA & Boot HAL are enabled)
AB_OTA_UPDATER := true

# Bringup flags
TARGET_INITIAL_BRINGUP := false
OVERRIDE_PRODUCT_COMPRESSED_APEX := false
TARGET_HAS_IR := true
TARGET_HAS_VIBRATOR := true
TARGET_SUPPORTS_SUSPEND ?= false

# Camera (Qualcomm CAMSS + mainline camera provider HAL with software ISP)
TARGET_CAMERA_PROVIDER_HAL := mainline

# Graphics (Adreno A650 hardware acceleration via Mesa Freedreno/Turnip + gralloc_gbm_mesa)
TARGET_GRAPHICS := mesa
TARGET_GRAPHICS_ALLOCATOR_HAL := gralloc_gbm_mesa
TARGET_GRAPHICS_COMPOSER_HAL := drm_hwcomposer

# Health (real PM8150B charger + QCOM FG + DS28E16 battery in 7.4-rc3 kernel)
TARGET_HEALTH_HAL := default-aidl

# Media (Qualcomm Venus hardware video codec via v4l2_codec2)
TARGET_MEDIA_C2_HAL := v4l2_codec2

# Radio (SDX55M 5G modem via ModemManager + mm-radio AIDL HAL)
TARGET_RADIO_HAL := mm-radio
PRODUCT_VENDOR_PROPERTIES += \
    ro.telephony.default_network=26,26

# Sensors (SLPI via libssc + hexagonrpcd-sdsp; omit sensors/config/ so SLPI
# loads the pre-parsed persist registry without writing temp.json to read-only HexagonFS)
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(DEVICE_PATH)/socinfo/,$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/socinfo/) \
    $(DEVICE_PATH)/sensors/sns_reg.conf:$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/sensors/sns_reg.conf

# Audio effects (use custom audio_effects.xml with Dolby Atmos)
TARGET_AUDIO_EFFECT_HAL_LEGACY_USE_AOSP_DEFAULT_EFFECTS := false

# SoC
TARGET_QCOM_SOC := sm8250-ac

# Inherit from mainline/qcom-common
$(call inherit-product, device/mainline/qcom-common/mainline_qcom-common.mk)

# AAPT
PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

# Audio
TARGET_AUDIO_MAINLINE_UCM_PROFILES := sm8250
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/audio/audio_effects.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects.xml \
    $(DEVICE_PATH)/audio/ucm2/conf.d/sm8250/xiaomi-alioth.conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/conf.d/sm8250/xiaomi-alioth.conf \
    $(DEVICE_PATH)/audio/ucm2/Xiaomi/Alioth/Alioth.conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/Xiaomi/Alioth/Alioth.conf \
    $(DEVICE_PATH)/audio/ucm2/Xiaomi/Alioth/HiFi.conf:$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/Xiaomi/Alioth/HiFi.conf

PRODUCT_PACKAGES += \
    hwservicemanager \
    libbundlewrapper \
    libreverbwrapper \
    libvisualizer \
    libdownmix \
    libldnhncr \
    libdynproc \
    libhapticgenerator

# Dolby Atmos (prebuilt blobs are 4KB-aligned; device uses 4KB kernel pages)
PRODUCT_CHECK_PREBUILT_MAX_PAGE_SIZE := false
$(call inherit-product, $(DEVICE_PATH)/audio/dolby.mk)

# Boot animation
TARGET_SCREEN_WIDTH := 1080
TARGET_SCREEN_HEIGHT := 2400
TARGET_BOOTANIMATION_HALF_RES := true

# Dalvik heap
$(call inherit-product, frameworks/native/build/phone-xhdpi-6144-dalvik-heap.mk)

# Dynamic partitions & Virtual A/B
PRODUCT_USE_DYNAMIC_PARTITIONS := true
$(call inherit-product, $(SRC_TARGET_DIR)/product/virtual_ab_ota/launch_with_vendor_ramdisk.mk)

# Firmware (Adreno A650 GPU + QCA6390 Wi-Fi/BT from upstream linux-firmware + Xiaomi-signed ZAP)
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/firmware/qcom/a650_gmu.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/a650_gmu.bin \
    $(DEVICE_PATH)/firmware/qcom/a650_sqe.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/a650_sqe.fw \
    vendor/xiaomi/sm8250-common/proprietary/vendor/firmware/a650_zap.elf:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sm8250/xiaomi/alioth/a650_zap.mbn \
    $(DEVICE_PATH)/firmware/ath11k/QCA6390/hw2.0/amss.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/QCA6390/hw2.0/amss.bin \
    $(DEVICE_PATH)/firmware/ath11k/QCA6390/hw2.0/m3.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/QCA6390/hw2.0/m3.bin \
    $(DEVICE_PATH)/firmware/ath11k/QCA6390/hw2.0/board-2.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/QCA6390/hw2.0/board-2.bin \
    $(DEVICE_PATH)/firmware/qca/htbtfw20.tlv:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/htbtfw20.tlv \
    $(DEVICE_PATH)/firmware/qca/htnv20.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/htnv20.bin

PRODUCT_PACKAGES += \
    all_symlink_firmware_alioth_fpc \
    all_symlink_firmware_alioth_sdx55m \
    all_symlink_firmware_alioth_slpi \
    all_symlink_firmware_alioth_venus \
    android.hardware.biometrics.fingerprint-service.alioth \
    ApertureOverlayAlioth \
    FrameworkResOverlayAlioth \
    SettingsOverlayAlioth \
    SystemUIOverlayAlioth \
    WifiResOverlayAlioth

# Images
PRODUCT_BUILD_BOOT_IMAGE := true
PRODUCT_BUILD_VENDOR_BOOT_IMAGE := true

# Init
PRODUCT_PACKAGES += \
    fstab.alioth \
    fstab.alioth.vendor_ramdisk \
    init.alioth.rc \
    init.alioth.sdx55m.sh \
    init.recovery.alioth.rc \
    ueventd.alioth.rc \
    use_memfd.rc

# Kernel
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/modprobe/modules.blocklist:$(TARGET_COPY_OUT_VENDOR_DLKM)/lib/modules/modules.blocklist

PRODUCT_PACKAGES += \
    modules.load.normal

PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Permissions
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.camera.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    $(DEVICE_PATH)/permissions/android.hardware.camera.flash.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash.xml \
    frameworks/native/data/etc/android.hardware.fingerprint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.fingerprint.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_ODM)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml

# Shipping API level (<= 33 keeps hwservicemanager enabled for Dolby HIDL DMS 2.0)
PRODUCT_SHIPPING_API_LEVEL := 33

# Soong namespaces
PRODUCT_SOONG_NAMESPACES += \
    $(DEVICE_PATH) \
    kernel/mainline/configs

# VINTF
TARGET_FOLLOWS_LATEST_VINTF_TARGET_LEVEL := true
