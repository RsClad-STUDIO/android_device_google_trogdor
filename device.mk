# The destructive internal-storage installer is isolated to the USB installer product.
PRODUCT_PACKAGES += \
    blkpg_resize \
    gpt_backup_verify

ifeq ($(PRODUCT_TROGDOR_INSTALLER),true)
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/scripts/install_to_emmc.sh:$(TARGET_COPY_OUT_VENDOR)/bin/install_to_emmc.sh \
    $(DEVICE_PATH)/init.trogdor.installer.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.trogdor.installer.rc

PRODUCT_PACKAGES += \
    InstallAndroid \
    installer_broker \
    installer_worker
endif