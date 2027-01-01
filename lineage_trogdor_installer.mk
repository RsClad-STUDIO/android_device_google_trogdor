#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

# Set before inheriting the common product so device.mk can gate installer-only
# packages, scripts and init services.
PRODUCT_TROGDOR_INSTALLER := true

$(call inherit-product, device/google/trogdor/lineage_trogdor.mk)

PRODUCT_NAME := lineage_trogdor_installer
PRODUCT_MODEL := Trogdor USB Installer
