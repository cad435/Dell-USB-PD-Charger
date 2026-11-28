# Shared PlatformIO POST script for the CH32V003 projects (bootloader/, charger/).
#
# Replaces the platform's bare-metal compiler/linker flags with the exact set the firmware was verified with.
# The bootloader fills its 1920-byte boot area completely; other flags (e.g. -msave-restore, nano.specs) change
# the code size.

Import("env", "projenv")

arch = ["-march=rv32ec", "-mabi=ilp32e"]
common = ["-g", "-Os", "-flto", "-ffunction-sections", "-fdata-sections", "-fmessage-length=0",
          "-msmall-data-limit=8", "-static-libgcc", "-nostdlib", "-Wall"] + arch


def is_clock_define(d):
    # the platform's clock macros are not used here (ch32v003fun has its own FUNCONF_* settings)
    name = d[0] if isinstance(d, (list, tuple)) else d
    return str(name).startswith(("SYSCLK_", "F_CPU"))


def apply(e):
    e.Replace(
        CCFLAGS=common,
        CFLAGS=[],
        CXXFLAGS=[],
        ASFLAGS=arch,
        ASPPFLAGS=["-x", "assembler-with-cpp"] + common,
        LINKFLAGS=common + ["-Wl,--gc-sections", "-Wl,--print-memory-usage", "-T", "$LDSCRIPT_PATH"],
        LIBS=["gcc"],
        CPPDEFINES=[d for d in e.get("CPPDEFINES", []) if not is_clock_define(d)],
    )


# env builds the third_party sources, projenv the project's own src/
for e in (env, projenv):
    apply(e)


# Link order as in the verified builds: ch32v003fun startup, then src/, then the other third_party sources in the
# order of custom_third_party. With LTO the order changes the layout of the binary.
import os

tp_dirs = [s.replace("/", "_").replace(".", "_") for s in env.GetProjectOption("custom_third_party", "").split()]


def link_rank(node):
    path = str(node).replace("\\", "/")
    for i, d in enumerate(tp_dirs):
        if "/third_party/%s/" % d in path:
            return -1 if d.startswith("ch32v003fun") else 1 + i
    return 0


env["LINKORDER"] = lambda sources: sorted(sources, key=link_rank)
env["LINKSOURCES"] = "${LINKORDER(SOURCES)}"   # LINKCOM is wrapped in TEMPFILE('...'), so no ${...} directly in it
env["LINKCOM"] = env["LINKCOM"].replace("$SOURCES", "$LINKSOURCES")
