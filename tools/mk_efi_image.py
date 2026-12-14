#!/usr/bin/env python3
"""Build the boot rootfs and a GPT/FAT32 UEFI USB image without root access."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


MIB = 1024 * 1024
ESP_OFFSET = MIB  # LBA 2048, aligned for USB flash and SSDs.
ESP_BYTES = 64 * MIB


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def check_output(path):
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"output must be a regular file: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)


def install_linux_lib(tree, source):
    with source.open("rb") as library:
        header = library.read(20)
    if header[:7] != b"\x7fELF\x01\x01\x01" or header[16:] != b"\x03\x00\x03\x00":
        raise ValueError(f"expected an i386 shared object: {source}")
    # i386 distributions build ld.so with different default search paths.
    # Use hard links so each library needs only one copy of its data blocks.
    target = tree / "lib" / source.name
    target.parent.mkdir(exist_ok=True)
    if target.exists():
        raise ValueError(f"duplicate Linux library: {source.name}")
    shutil.copyfile(source, target)
    target.chmod(0o755)
    for directory in ("lib32", "usr/lib32", "lib/i386-linux-gnu", "usr/lib/i386-linux-gnu"):
        (tree / directory).mkdir(parents=True, exist_ok=True)
        os.link(target, tree / directory / source.name)


def rootfs(args):
    check_output(args.output)
    with tempfile.TemporaryDirectory(prefix="rootfs-", dir=args.output.parent) as tmp:
        tmp = Path(tmp)
        tree = tmp / "tree"
        tree.mkdir()
        for name in ("dev", "proc", "tmp"):
            (tree / name).mkdir()
        for program in args.programs:
            name = "init" if program.name == "init.elf" else program.name
            if (tree / name).exists():
                raise ValueError(f"duplicate rootfs name: {name}")
            shutil.copyfile(program, tree / name)
            (tree / name).chmod(0o755)
        for library in args.linux_lib:
            install_linux_lib(tree, library)
        image = tmp / "rootfs.img"
        with image.open("wb") as file:
            file.truncate(16 * MIB)
        # Explicit legacy features match the kernel's ext2 reader/writer.
        run("mkfs.ext2", "-q", "-F", "-b", "1024", "-I", "128", "-m", "0",
            "-O", "none,filetype,sparse_super,large_file", "-L", "ANTIGRAVITY",
            "-d", tree, image)
        os.replace(image, args.output)


def efi(args):
    check_output(args.output)
    args.esp_dir.mkdir(parents=True, exist_ok=True)
    (args.esp_dir / "EFI/BOOT").mkdir(parents=True, exist_ok=True)
    (args.esp_dir / "boot").mkdir(parents=True, exist_ok=True)
    files = [(args.app, "EFI/BOOT/BOOTX64.EFI"), (args.kernel, "boot/kernel.bin")]
    if args.rootfs:
        files.append((args.rootfs, "boot/rootfs.img"))
    for source, target in files:
        shutil.copyfile(source, args.esp_dir / target)
    # Always rewrite the command line; a previous build must not leak options.
    cmdline = os.environ.get("EFI_CMDLINE", "init=/sh.elf").strip()
    (args.esp_dir / "cmdline.txt").write_text(cmdline + "\n", encoding="ascii")

    with tempfile.TemporaryDirectory(prefix="efi-", dir=args.output.parent) as tmp:
        tmp = Path(tmp)
        disk = tmp / "disk.img"
        fat = tmp / "esp.img"
        with disk.open("wb") as file:
            file.truncate(96 * MIB)
        # sgdisk supplies both GPT headers, CRCs and a protective MBR.
        run("sgdisk", "--clear", "--new=1:2048:+64M", "--typecode=1:ef00",
            "--change-name=1:AntigravityESP", disk)
        with fat.open("wb") as file:
            file.truncate(ESP_BYTES)
        run("mkfs.vfat", "-F", "32", "-s", "1", "-n", "ANTIGRAVITY",
            "-h", "2048", fat)
        run("mmd", "-i", fat, "::EFI", "::EFI/BOOT", "::boot")
        for _, target in files:
            run("mcopy", "-i", fat, args.esp_dir / target, "::" + target)
        run("mcopy", "-i", fat, args.esp_dir / "cmdline.txt", "::cmdline.txt")
        with disk.open("r+b") as output, fat.open("rb") as source:
            output.seek(ESP_OFFSET)
            shutil.copyfileobj(source, output)
        os.replace(disk, args.output)
    print(f"UEFI image: {args.output} (GPT, 64 MiB FAT32 ESP)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    root = commands.add_parser("rootfs")
    root.add_argument("--output", type=Path, required=True)
    root.add_argument("--linux-lib", type=Path, action="append", default=[])
    root.add_argument("programs", type=Path, nargs="+")
    root.set_defaults(build=rootfs)
    image = commands.add_parser("efi")
    image.add_argument("--output", type=Path, required=True)
    image.add_argument("--esp-dir", type=Path, required=True)
    image.add_argument("--app", type=Path, required=True)
    image.add_argument("--kernel", type=Path, required=True)
    image.add_argument("--rootfs", type=Path)
    image.set_defaults(build=efi)
    args = parser.parse_args()
    try:
        args.build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"image build failed: {error}\n")


if __name__ == "__main__":
    main()
