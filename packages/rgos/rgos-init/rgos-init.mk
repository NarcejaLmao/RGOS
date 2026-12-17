RGOS_INIT_VERSION = 1
RGOS_INIT_SITE = $(RGOS_SRC)/init
RGOS_INIT_SITE_METHOD = local

define RGOS_INIT_BUILD_CMDS
	$(TARGET_CC) -static -O2 -Wall -include $(BR2_EXTERNAL_RGOS_PATH)/device_profile.h -I$(RGOS_SRC)/common -I$(RGOS_GEN) -o $(@D)/rgos-init $(@D)/init.c $(@D)/share.c $(@D)/bootlog.c
	$(TARGET_CC) -static -O2 -Wall -include $(BR2_EXTERNAL_RGOS_PATH)/device_profile.h -I$(RGOS_SRC)/common -o $(@D)/rgos-update-screen $(@D)/update_screen.c
endef

define RGOS_INIT_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/rgos-init $(TARGET_DIR)/opt/rgos/init
	$(INSTALL) -D -m 0755 $(@D)/rgos-update-screen $(TARGET_DIR)/opt/rgos/update-screen
endef

$(eval $(generic-package))
