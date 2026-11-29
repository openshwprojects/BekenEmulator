"""Shared build, flash-image and provenance helpers for ESP-IDF fixtures."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys


def run(command, env):
    print("+", " ".join(map(str, command)), flush=True)
    subprocess.run([str(item) for item in command], env=env, check=True)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def describe_build(output, source, sdk):
    description = json.loads((output / "project_description.json").read_text(encoding="utf-8"))
    if (description["target"] != "esp32" or Path(description["idf_path"]).resolve() != sdk
            or Path(description["project_path"]).resolve() != source):
        raise ValueError("existing build does not match this ESP32 fixture and selected SDK")
    return description


def merge_firmware(output, source, description, env, project, metadata):
    flash_args = json.loads((output / "flasher_args.json").read_text(encoding="utf-8"))
    image = output / (project + "_flash.bin")
    parts, part_hashes = [], {}
    for offset, relative in sorted(flash_args["flash_files"].items(), key=lambda item: int(item[0], 0)):
        binary = (output / relative).resolve()
        if output not in binary.parents or not binary.is_file():
            raise ValueError("missing or out-of-build firmware part: " + str(binary))
        parts.extend((offset, binary))
        part_hashes[relative] = sha256(binary)
    settings = flash_args["flash_settings"]
    source_hashes = {str(path.relative_to(source)): sha256(path)
                     for path in sorted(source.rglob("*")) if path.is_file()}
    config_hash = sha256(output / "sdkconfig")
    elf_hash = sha256(output / (project + ".elf"))
    if metadata.get("reused_build"):
        provenance = output / "provenance.json"
        if not provenance.is_file():
            raise ValueError("--merge-only requires provenance from a successful fixture build")
        previous = json.loads(provenance.read_text(encoding="utf-8"))
        expected = {"source_sha256": source_hashes, "sdkconfig_sha256": config_hash,
                    "elf_sha256": elf_hash, "firmware_parts_sha256": part_hashes}
        if any(previous.get(key) != value for key, value in expected.items()):
            raise ValueError("fixture inputs or build artifacts changed; rebuild before recording provenance")
    run([sys.executable, "-m", "esptool", "--chip", "esp32", "merge_bin", "-o", image,
         "--fill-flash-size", "4MB", "--flash_mode", settings["flash_mode"],
         "--flash_freq", settings["flash_freq"], "--flash_size", settings["flash_size"], *parts], env)
    record = dict(metadata)
    record.update({
        "sdk": description["idf_path"], "idf_version": description.get("git_revision"),
        "compiler": description["c_compiler"],
        "compiler_version": subprocess.check_output(
            [description["c_compiler"], "--version"], env=env, text=True).splitlines()[0],
        "sdkconfig_sha256": config_hash,
        "source_sha256": source_hashes,
        "firmware_parts_sha256": part_hashes,
        "elf_sha256": elf_hash,
        "image_sha256": sha256(image), "image": str(image),
    })
    (output / "provenance.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    return image
