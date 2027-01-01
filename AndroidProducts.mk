PRODUCT_MAKEFILES := \
    $(LOCAL_DIR)/lineage_trogdor.mk \
    $(LOCAL_DIR)/lineage_trogdor_installer.mk

# Daily-use build: production user variant by default.
# Keep userdebug available as an ADB-root diagnostic build; it does not add
# an app-facing su daemon or Magisk.
COMMON_LUNCH_CHOICES := \
    lineage_trogdor-cp2a-user \
    lineage_trogdor-cp2a-userdebug \
    lineage_trogdor_installer-cp2a-userdebug
