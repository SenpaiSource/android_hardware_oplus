#
# Copyright (C) 2023 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

ifneq ($(TARGET_IS_TABLET),true)
PRODUCT_PACKAGES += \
    CarrierConfigResCommon
endif

PRODUCT_PACKAGES += \
    FrameworksResGeneric \
    SettingsProviderResGeneric

PRODUCT_SOONG_NAMESPACES += \
    $(LOCAL_PATH)
