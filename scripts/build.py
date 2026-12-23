# PlatformIO pre-script: version from git, OTA password from secrets.h, size check.
import os
import re
import subprocess
import sys

Import("env")  # noqa: F821

root = env.subst("$PROJECT_DIR")  # noqa: F821


def git(*args):
    try:
        return subprocess.check_output(["git", "-C", root, *args], text=True, stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return ""


version = git("rev-parse", "--short=10", "HEAD") or "unknown"
if git("status", "--porcelain", "--untracked-files=no"):
    version += "-dirty"
if os.environ.get("FW_TAG"):  # makes an otherwise identical build a different one
    version += "-" + re.sub(r"[^A-Za-z0-9_.]", "", os.environ["FW_TAG"])[:16]
env.Append(CPPDEFINES=[("FW_VERSION", env.StringifyMacro(version))])  # noqa: F821
print(f"Firmware version: {version}")

# The upload needs the password the *running* firmware was built with. Set the
# OTA_PASSWORD environment variable when changing it; otherwise it is secrets.h.
if env.subst("$PIOENV") == "ota":  # noqa: F821
    password = os.environ.get("OTA_PASSWORD")
    if not password:
        try:
            with open(os.path.join(root, "include", "secrets.h")) as f:
                m = re.search(r'^\s*#define\s+OTA_PASSWORD\s+"([^"]+)"', f.read(), re.M)
            password = m and m.group(1)
        except OSError:
            pass
    if password:
        # Not UPLOADERFLAGS: the platform overwrites those after this script.
        env.Append(UPLOAD_FLAGS=[f"--auth={password}"])  # noqa: F821

# Filesystem 1.25 MB: must hold the fallback copy plus a new upload.
MAX_IMAGE = 600 * 1024


def check_size(source, target, env):
    size = os.path.getsize(str(target[0]))
    if size > MAX_IMAGE:
        sys.stderr.write(f"firmware.bin is {size} bytes; over {MAX_IMAGE} an OTA upload no longer fits\n")
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", check_size)  # noqa: F821
