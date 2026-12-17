RGOS_RETROARCH_VERSION = rgos
RGOS_RETROARCH_SITE = $(RGOS_RA_SRC)
RGOS_RETROARCH_SITE_METHOD = local
RGOS_RETROARCH_ENV = CFLAGS="-O2 -mcpu=cortex-a53 -ffunction-sections -fdata-sections" CXXFLAGS="-O2 -mcpu=cortex-a53 -ffunction-sections -fdata-sections" LDFLAGS="-Wl,--gc-sections"

# no GL/X11/ALSA/udev/SDL/network: only libc is needed, video is our fb driver. GLES/EGL are NOT linked: patch_retroarch.py defines
# HAVE_OPENGLES/HAVE_OPENGLES3 so RetroArch grants GLES contexts, and rgos_gfx.c dlopen()s the vendor libEGL/libGLESv2 staged by
# tools/grab_gpu.sh. (Configuring --enable-opengles/--enable-egl would pull in RetroArch's gl driver and a platform context driver.)
define RGOS_RETROARCH_CONFIGURE_CMDS
	cd $(@D) && $(TARGET_CONFIGURE_OPTS) $(RGOS_RETROARCH_ENV) CROSS_COMPILE=$(TARGET_CROSS) PKG_CONF_PATH=none \
		./configure --disable-menu --disable-networking --disable-opengl --disable-opengl_core \
		--disable-opengl1 --disable-vulkan --disable-egl --disable-x11 --disable-wayland \
		--disable-udev --disable-alsa --disable-pulse --disable-oss --disable-sdl --disable-sdl2 \
		--disable-ffmpeg --disable-qt --disable-freetype --disable-kms --disable-discord \
		--disable-pipewire --disable-jack --disable-v4l2 --disable-cdrom
endef

define RGOS_RETROARCH_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(RGOS_RETROARCH_ENV) $(MAKE) -C $(@D) OPTIMIZE_FLAG=-O2
endef

define RGOS_RETROARCH_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/retroarch $(TARGET_DIR)/opt/rgos/bin/retroarch
	$(INSTALL) -D -m 0644 $(RGOS_SRC)/retroarch/retroarch.cfg $(TARGET_DIR)/opt/rgos/etc/retroarch.cfg
endef

$(eval $(generic-package))
