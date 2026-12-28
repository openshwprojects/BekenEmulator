"""Generate an erased, full-size flash dump using PlatformIO's upload offsets."""
from pathlib import Path

Import("env")


def merge_flash(source, target, env):
    flash_size = env.BoardConfig().get("upload.flash_size")
    if not flash_size.upper().endswith("MB"):
        raise ValueError("Expected board flash_size in MB")
    flash = bytearray(b"\xff") * (int(flash_size[:-2]) * 1024 * 1024)
    images = [(int(str(offset), 0), Path(env.subst(str(path))))
              for offset, path in env.get("FLASH_EXTRA_IMAGES", [])]
    images.append((int(env.subst("$ESP32_APP_OFFSET"), 0),
                   Path(env.subst("$BUILD_DIR/${PROGNAME}.bin"))))
    previous_end = 0
    for offset, path in sorted(images):
        data = path.read_bytes()
        end = offset + len(data)
        if offset < previous_end or end > len(flash):
            raise ValueError("Overlapping or oversized flash image: " + str(path))
        flash[offset:end] = data
        previous_end = end
        print("Flash: 0x%06x %s (%d bytes)" % (offset, path.name, len(data)))
    output = Path(str(target[0]))
    output.write_bytes(flash)
    print("Emulator flash: " + str(output))


inputs = ["$BUILD_DIR/${PROGNAME}.bin"]
inputs.extend(path for _, path in env.get("FLASH_EXTRA_IMAGES", []))
flash_target = env.Command("$BUILD_DIR/flash.bin", inputs, merge_flash)
env.Depends(flash_target, env.subst("$PROJECT_DIR/merge_flash.py"))
env.Alias("buildprog", flash_target)
