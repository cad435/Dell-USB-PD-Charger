# Shared PlatformIO PRE script for the CH32V003 projects (bootloader/, charger/).
#
# - Adds include/, board.h and third_party/ to the include path (third_party needs the project's funconfig.h).
# - Builds the third_party sources listed in "custom_third_party" (paths relative to third_party/).
# - custom_fw_root: path from the project to firmware/ch32v003 (default ".."), for projects that live elsewhere.
# - custom_jump_to_bootloader = yes: before an upload, run "<project>/dellpd_bridge.py bootloader" so a running
#   test bridge reboots into the USB bootloader.

import os
import subprocess
import time

Import("env")

project = env.subst("$PROJECT_DIR")
root = os.path.normpath(os.path.join(project, env.GetProjectOption("custom_fw_root", "..")))
third_party = os.path.join(root, "third_party")

env.Append(CPPPATH=[os.path.join(project, "include"), root] +
           [os.path.join(third_party, d) for d in ("ch32v003fun", "rv003usb", "tinyusb")])

# One build directory per source: rv003usb.c and rv003usb.S would both become rv003usb.o otherwise.
for src in env.GetProjectOption("custom_third_party", "").split():
    env.BuildSources(os.path.join("$BUILD_DIR", "third_party", src.replace("/", "_").replace(".", "_")),
                     third_party, src_filter=["-<*>", "+<%s>" % src])

if env.GetProjectOption("custom_jump_to_bootloader", "no").lower() in ("yes", "true", "1"):
    def jump_to_bootloader(source, target, env):
        tool = os.path.join(project, "dellpd_bridge.py")
        r = subprocess.run([env.subst("$PYTHONEXE"), tool, "bootloader"], capture_output=True, text=True)
        if r.returncode == 0:
            print("Bridge is rebooting into the USB bootloader")
            time.sleep(3)
        else:
            print("No running bridge found; the board must already be in the bootloader (replug USB)")

    env.AddPreAction("upload", jump_to_bootloader)
