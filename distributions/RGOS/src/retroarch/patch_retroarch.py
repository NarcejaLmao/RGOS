"""Register the rgos video driver in a RetroArch source tree (argv[1])."""
import os, sys
root = sys.argv[1]
def sub(path, a, b):
    path = os.path.join(root, path)
    with open(path) as f:
        s = f.read()
    if s.count(a) != 1:
        sys.exit(f"patch_retroarch: anchor not found exactly once in {path}: {a!r}")
    with open(path, "w") as f:
        f.write(s.replace(a, b))
sub("Makefile.common", "ifneq ($(findstring FPGA,$(OS)),)\n   OBJ += gfx/drivers/fpga_gfx.o",
    "OBJ += gfx/drivers/rgos_gfx.o\nDEFINES += -DHAVE_RGOSFB -DRGOS_HW_GLES -DHAVE_OPENGLES -DHAVE_OPENGLES3\n\nifneq ($(findstring FPGA,$(OS)),)\n   OBJ += gfx/drivers/fpga_gfx.o")
sub("gfx/video_driver.h", "extern video_driver_t video_fpga;", "extern video_driver_t video_fpga;\nextern video_driver_t video_rgos;")
sub("gfx/video_driver.c", "#ifdef HAVE_FPGA\n   &video_fpga,", "#ifdef HAVE_RGOSFB\n   &video_rgos,\n#endif\n#ifdef HAVE_FPGA\n   &video_fpga,")
# Hardware rendering. HAVE_OPENGLES/HAVE_OPENGLES3 are defined (Makefile.common above) WITHOUT configuring RetroArch's own GL
# drivers, which need a platform context driver that does not exist for these GPUs. All they do is make
# dynamic_request_hw_context() grant OpenGL ES 2/3 contexts and refuse desktop GL/Vulkan, and keep video_driver_find_driver()
# on the rgos driver, which does its own EGL/GLES through dlopen (see rgos_gfx.c). The preferred context for the rgos driver
# is ES3, so a core that asks what to use (Flycast) picks GLES instead of walking Vulkan -> GL core -> GL.
sub("runloop.c", '            else if (memcmp(video_driver_name, "d3d11", sizeof("d3d11")) == 0)',
    '            else if (memcmp(video_driver_name, "rgos", sizeof("rgos")) == 0)\n'
    '            {\n'
    '               *cb = RETRO_HW_CONTEXT_OPENGLES3;\n'
    '               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_OPENGLES3.\\n");\n'
    '            }\n'
    '            else if (memcmp(video_driver_name, "d3d11", sizeof("d3d11")) == 0)')
