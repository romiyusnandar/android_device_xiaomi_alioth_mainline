#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# Dolby Atmos audio-only integration from hardware/dolby (omits deprecated
# HIDL android.hardware.media.c2@1.0::IComponentStore/default1 and Dolby
# Vision HALs which are incompatible with FCM 202604 / mainline).
#

DOLBY_PATH := hardware/dolby

PRODUCT_SOONG_NAMESPACES += \
    $(DOLBY_PATH)

AUDIO_FEATURE_ENABLED_DS2_DOLBY_DAP := true

# SEPolicy (audio DMS only; omit vision)
BOARD_VENDOR_SEPOLICY_DIRS += \
    $(DOLBY_PATH)/sepolicy/vendor \
    $(DOLBY_PATH)/sepolicy/vendor/aidl

# VINTF (DMS HIDL 2.0)
PRODUCT_PACKAGES += \
    vendor.dolby.hardware.dms@2.0-service.xml

# Dolby tuning configs
PRODUCT_COPY_FILES += \
    $(DOLBY_PATH)/proprietary/vendor/etc/dolby/dax-default-spatializer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-default-spatializer.xml \
    $(DOLBY_PATH)/proprietary/vendor/etc/dolby/dax-default.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-default.xml \
    $(DOLBY_PATH)/proprietary/vendor/etc/dolby/dax-moto_1.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-moto_1.xml \
    $(DOLBY_PATH)/proprietary/vendor/etc/dolby/dax-moto_2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-moto_2.xml \
    $(DOLBY_PATH)/proprietary/vendor/etc/dolby/dax-moto_3.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-moto_3.xml

# Init
PRODUCT_PACKAGES += \
    init.dolby.rc

PRODUCT_COPY_FILES += \
    $(DOLBY_PATH)/proprietary/vendor/etc/init/vendor.dolby.hardware.dms@2.0-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.dolby.hardware.dms@2.0-service.rc

# Properties
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.audio.spatializer_enabled=true \
    ro.audio.spatializer_transaural_enabled_default=false \
    ro.audio.stereo_spatialization_enabled=true \
    persist.vendor.audio.spatializer.speaker_enabled=false

PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.dolby.dax.version=DAX3_3.7.0.8_r1 \
    vendor.audio.dolby.ds2.hardbypass=false \
    vendor.audio.dolby.ds2.enabled=false

# Apps & volume sync
PRODUCT_PACKAGES += \
    RemovePackagesDolby \
    DSPVolumeSynchronizer \
    LunarisDolby

# Dolby Atmos & Spatial Audio libraries & DMS service
PRODUCT_PACKAGES += \
    libstagefright_foundation-v33 \
    libdapparamstorage-spatial \
    libspatializerparamstorage \
    libstagefright_foundation-spatial \
    libswspatializer \
    vendor.dolby.hardware.dms@2.0-spatial \
    libdapparamstorage-dolby \
    libdapparamstorage \
    libstagefright_foundation-dolby \
    libswdap \
    libswgamedap \
    libswvqe \
    vendor.dolby.hardware.dms@2.0-dolby \
    vendor.dolby.hardware.dms@2.0 \
    libdeccfg \
    libdlbdsservice \
    liboem_specific \
    vendor.dolby.hardware.dms@2.0-impl \
    vendor.dolby.hardware.dms@2.0-service \
    libdlbpreg \
    libstagefright_foundation-atmos \
    libdlbvol \
    vendor.dolby.hardware.dms@2.0-atmos.so
