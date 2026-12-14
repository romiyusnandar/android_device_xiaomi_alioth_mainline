#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

PRODUCT_MAKEFILES := \
    aosp_alioth_mainline:$(LOCAL_DIR)/aosp_alioth_mainline.mk \
    lineage_alioth_mainline:$(LOCAL_DIR)/lineage_alioth_mainline.mk

$(foreach build_type, user userdebug eng, \
    $(eval COMMON_LUNCH_CHOICES += aosp_alioth_mainline-$(build_type)) \
    $(eval COMMON_LUNCH_CHOICES += lineage_alioth_mainline-$(build_type)))
