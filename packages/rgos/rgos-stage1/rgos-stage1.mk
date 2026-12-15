RGOS_STAGE1_VERSION = 1
RGOS_STAGE1_SITE = $(RGOS_SRC)/init
RGOS_STAGE1_SITE_METHOD = local

define RGOS_STAGE1_BUILD_CMDS
	$(TARGET_CC) -static -O2 -Wall -include $(BR2_EXTERNAL_RGOS_PATH)/device_profile.h -I$(RGOS_SRC)/common -o $(@D)/rgos-stage1 $(@D)/stage1.c
endef

define RGOS_STAGE1_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/rgos-stage1 $(TARGET_DIR)/opt/rgos/stage1
endef

$(eval $(generic-package))
