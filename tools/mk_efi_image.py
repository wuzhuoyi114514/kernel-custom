#!/usr/bin/env python3
"""Build the boot rootfs and a GPT/FAT32 UEFI USB image without root access."""

import argparse
import fcntl
import os
import re
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile


MIB = 1024 * 1024
ESP_OFFSET = MIB  # LBA 2048, aligned for USB flash and SSDs.
ESP_BYTES = 64 * MIB
ROOT_OFFSET = ESP_OFFSET + ESP_BYTES
CONFIG = Path(__file__).resolve().parent.parent / "rootfs/etc"
DIRECTORIES = (
    "bin", "boot", "dev", "etc", "home", "lib", "media", "mnt", "opt", "proc",
    "root", "run", "sbin", "srv", "sys", "tmp", "usr", "var",
    "usr/bin", "usr/include", "usr/lib", "usr/local", "usr/local/bin", "usr/local/lib",
    "usr/local/sbin", "usr/sbin", "usr/share", "usr/share/akaos", "usr/src",
    "var/cache", "var/lib", "var/log", "var/spool", "var/tmp",
)
DIRECTORY_MODES = {"root": 0o700, "tmp": 0o1777, "var/tmp": 0o1777}


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def check_output(path):
    if path.is_symlink() or (path.exists() and not path.is_file()):
        raise ValueError(f"output must be a regular file: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)


def check_name(name):
    # The VFS handles 31-byte components. debugfs takes quoted, line-based commands.
    if (not name or name in (".", "..") or len(os.fsencode(name)) > 31
            or any(ch in name for ch in '"\r\n')):
        raise ValueError(f"unsupported rootfs name: {name!r}")


def program_path(program):
    if program.suffix == ".sh":
        return Path("usr/share/akaos") / program.name
    if program.suffix != ".elf":
        return Path("usr/local/bin") / program.name
    name = program.stem
    if name in ("sh", "shell", "ps", "uname", "dmesg", "cp", "mv", "rm", "touch", "grep"):
        return Path("bin") / name
    if name == "desktop64":
        return Path("usr/bin/desktop")
    if name in ("init", "initctl"):
        return Path("sbin") / name
    return Path("usr/bin") / name


def populate(tree, programs, linux_elf):
    for directory in DIRECTORIES:
        path = tree / directory
        path.mkdir()
        path.chmod(DIRECTORY_MODES.get(directory, 0o755))
    files = [(source, Path("etc") / source.name) for source in sorted(CONFIG.iterdir())]
    files.extend((program, program_path(program)) for program in programs)
    files.extend((program, Path("usr/local/bin") / program.name) for program in linux_elf)
    for source, path in files:
        target = tree / path
        check_name(path.name)
        if target.exists():
            raise ValueError(f"duplicate rootfs path: /{path}")
        shutil.copyfile(source, target)
        target.chmod(0o755 if path.parent.name in ("bin", "sbin") else 0o644)


def install_linux_lib(tree, source):
    check_name(source.name)
    with source.open("rb") as library:
        header = library.read(20)
    if header[:7] != b"\x7fELF\x01\x01\x01" or header[16:] != b"\x03\x00\x03\x00":
        raise ValueError(f"expected an i386 shared object: {source}")
    # i386 distributions build ld.so with different default search paths.
    # Use hard links so each library needs only one copy of its data blocks.
    target = tree / "lib" / source.name
    if target.exists():
        raise ValueError(f"duplicate Linux library: {source.name}")
    shutil.copyfile(source, target)
    target.chmod(0o755)
    for directory in ("lib32", "usr/lib32", "lib/i386-linux-gnu", "usr/lib/i386-linux-gnu"):
        (tree / directory).mkdir(exist_ok=True)
        (tree / directory).chmod(0o755)
        os.link(target, tree / directory / source.name)


def debugfs(image, commands, cwd=None, writable=True):
    # debugfs reports command failures on stderr even when its exit code is 0.
    result = subprocess.run(["debugfs", *(["-w"] if writable else []),
                             "-f", "-", image.resolve()], cwd=cwd,
                            input="\n".join(commands) + "\n", text=True,
                            capture_output=True, check=True, env={**os.environ, "LC_ALL": "C"})
    errors = [line for line in result.stderr.splitlines() if not line.startswith("debugfs ")]
    if errors:
        raise ValueError("\n".join(errors))
    return result.stdout


def install(args):
    """Update an existing BIOS disk without formatting it or replacing local config."""
    check_output(args.image)
    with tempfile.TemporaryDirectory(prefix="install-", dir=args.image.parent) as tmp:
        tree = Path(tmp) / "tree"
        tree.mkdir()
        populate(tree, args.programs, [])
        image = Path(tmp) / "disk.img"
        shutil.copy2(args.image, image)
        # Inspect existing parents in order. Missing directories and their
        # children are created in the same batch as the files they contain.
        commands = []
        entries = {}
        parents = {str(Path(d).parent) for d in DIRECTORIES}
        parents.update(str(p.relative_to(tree).parent) for p in tree.rglob("*") if p.is_file())
        for directory in ("", *DIRECTORIES):
            if directory and directory not in entries:
                mode = DIRECTORY_MODES.get(directory, 0o755)
                commands.extend([f"mkdir /{directory}", f"sif /{directory} mode 0{stat.S_IFDIR | mode:o}"])
                continue
            if directory and not stat.S_ISDIR(entries[directory]):
                raise ValueError(f"expected directory at /{directory}")
            if directory and directory not in parents:
                continue
            listing = debugfs(image, [f"ls -p /{directory}"])
            for line in listing.splitlines():
                if line.startswith("/"):
                    _, _, mode, _, _, name, *_ = line.split("/")
                    entries[str(Path(directory) / name)] = int(mode, 8)
        legacy = {program.name for program in args.programs if program.suffix == ".elf"}
        if "init.elf" in legacy:
            legacy.add("init")
        for old in sorted(legacy):
            if old in entries and stat.S_ISREG(entries[old]):
                commands.append(f'rm "/{old}"')
        for source in sorted(tree.rglob("*")):
            if not source.is_file():
                continue
            path = str(source.relative_to(tree))
            if path in entries:
                if path.startswith("etc/"):
                    continue
                if not stat.S_ISREG(entries[path]):
                    raise ValueError(f"expected regular file at /{path}")
                commands.append(f'rm "/{path}"')
            commands.append(f'write "{path}" "/{path}"')
        debugfs(image, commands, cwd=tree)
        os.replace(image, args.image)


def set_image_owners(image, tree, extra_commands=()):
    """Replace the host IDs inherited by mkfs -d before publishing the image."""
    commands = []
    for path in tree.rglob("*"):
        name = path.relative_to(tree)
        # Linux runtime names may exceed the native program name limit.
        if any(ch in str(name) for ch in '"\r\n'):
            raise ValueError(f"unsupported debugfs path: {name!r}")
        commands.extend([f'sif "/{name}" uid 0', f'sif "/{name}" gid 0'])
    commands.extend(extra_commands)
    debugfs(image, commands)


def rootfs(args):
    check_output(args.output)
    with tempfile.TemporaryDirectory(prefix="rootfs-", dir=args.output.parent) as tmp:
        tmp = Path(tmp)
        tree = tmp / "tree"
        tree.mkdir()
        populate(tree, args.programs, args.linux_elf)
        for library in args.linux_lib:
            install_linux_lib(tree, library)
        image = tmp / "rootfs.img"
        with image.open("wb") as file:
            file.truncate(16 * MIB)
        # Explicit legacy features match the kernel's ext2 reader/writer.
        run("mkfs.ext2", "-q", "-F", "-b", "1024", "-I", "128", "-m", "0",
            "-O", "none,filetype,sparse_super,large_file", "-L", "AKAOS",
            "-d", tree, image)
        set_image_owners(image, tree)
        os.replace(image, args.output)


def boot_entries(image, directories=()):
    """Inspect only the directories needed by the init upgrade, without writes."""
    entries = {}
    for directory in dict.fromkeys(("", "bin", "sbin", "etc", "usr", "usr/bin", "run", *directories)):
        if directory:
            entry = entries.get(directory)
            if entry is None:
                continue
            if not stat.S_ISDIR(entry[0]):
                raise ValueError(f"expected directory at /{directory}")
        listing = debugfs(image, [f"ls -p /{directory}"], writable=False)
        for line in listing.splitlines():
            if line.startswith("/"):
                _, inode, mode, uid, gid, name, *_ = line.split("/")
                if int(inode) and name not in (".", ".."):
                    entries[str(Path(directory) / name)] = (int(mode, 8), int(uid), int(gid))
    return entries


def upgrade_init(seed, output):
    """Upgrade boot programs on a private copy and retain the original as backup."""
    # QEMU uses POSIX/OFD byte-range locks. Hold the old inode through publication.
    with output.open("r+b") as original:
        try:
            fcntl.lockf(original, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError(f"persistent disk is in use: {output}") from error
        source_entries = boot_entries(seed)
        entries = boot_entries(output)
        programs = ["sbin/init", "sbin/initctl", "bin/sh"]
        if "usr/bin/login" in source_entries:
            programs.append("usr/bin/login")
        for name in ("useradd", "userdel", "passwd", "su", "sudo", "groups"):
            if "usr/bin/" + name in source_entries:
                programs.append("usr/bin/" + name)
        directories = []
        for runtime in ("login", "wayland", "apps", "shells"):
            manifest_path = f"etc/{runtime}.files"
            if manifest_path not in source_entries:
                continue
            with tempfile.TemporaryDirectory(dir=output.parent) as manifest_dir:
                manifest = Path(manifest_dir).resolve() / f"{runtime}.files"
                debugfs(seed, [f'dump /{manifest_path} "{manifest}"'], writable=False)
                paths = manifest.read_text().splitlines()
            prefixes = ("usr/bin/", "usr/lib/", "usr/lib64/", "lib/", "lib64/")
            exact_paths = ()
            if runtime == "shells":
                prefixes += ("usr/share/fish/", "usr/share/zsh/", "usr/share/terminfo/")
                exact_paths = ("bin/bash", "bin/zsh", "bin/fish")
            elif runtime == "apps":
                exact_paths = ("usr/share/file/misc/magic.mgc", "usr/share/misc/magic.mgc",
                               "usr/share/file/magic.mgc", "usr/share/magic.mgc")
            for path in paths:
                relative = Path(path)
                if (not re.fullmatch(r"[A-Za-z0-9_./+\-]+", path) or
                    relative.is_absolute() or ".." in relative.parts or path != str(relative) or
                    not (path in exact_paths or path.startswith(prefixes))):
                    raise ValueError(f"invalid {runtime} runtime path {path!r}")
                directories.extend(str(parent) for parent in reversed(relative.parents) if str(parent) != ".")
            programs.extend(paths)
            programs.append(manifest_path)
        if directories:
            source_entries = boot_entries(seed, directories)
            entries = boot_entries(output, directories)
        if "etc/wayland.files" in source_entries:
            for name in ("desktop", "wayland_client", "wltest"):
                programs.append("usr/bin/" + name)
        programs = list(dict.fromkeys(programs))
        configs = ["etc/inittab", "etc/rcS", "etc/rc.shutdown"]
        if "usr/bin/sudo" in source_entries:
            configs.append("etc/sudoers")
        with tempfile.TemporaryDirectory(prefix="init-upgrade-", dir=output.parent) as tmp:
            tmp = Path(tmp).resolve()
            candidates = []
            seed_dumps = []
            old_dumps = []
            for index, path in enumerate(programs + configs):
                if path not in source_entries or not stat.S_ISREG(source_entries[path][0]):
                    raise ValueError(f"init upgrade seed lacks regular file /{path}")
                old = entries.get(path)
                if old and not stat.S_ISREG(old[0]):
                    raise ValueError(f"expected regular file at /{path}")
                if path in configs and old:
                    continue  # Keep local service definitions and hooks.
                source = tmp / f"new-{index}"
                mode = (stat.S_IMODE(source_entries[path][0]) if path in programs else
                        0o440 if path == "etc/sudoers" else 0o644)
                seed_dumps.append(f'dump /{path} "{source}"')
                previous = None
                if old == (stat.S_IFREG | mode, 0, 0):
                    previous = tmp / f"old-{index}"
                    old_dumps.append(f'dump /{path} "{previous}"')
                candidates.append((path, source, mode, previous))
            # A runtime manifest can contain thousands of completion scripts.
            # Open each image once per batch, then compare the staged files.
            debugfs(seed, seed_dumps, writable=False)
            if old_dumps:
                debugfs(output, old_dumps, writable=False)
            changes = []
            for path, source, mode, previous in candidates:
                if previous is not None and previous.read_bytes() == source.read_bytes():
                    continue
                changes.append((path, source, mode))
            if not changes:
                return
            image = tmp / "root.img"
            # Opening and closing another descriptor for output would release
            # this process's POSIX locks. Copy through the locked descriptor.
            with image.open("wb") as staged:
                original.seek(0)
                shutil.copyfileobj(original, staged)
                os.fchmod(staged.fileno(), stat.S_IMODE(os.fstat(original.fileno()).st_mode))
            run("e2fsck", "-fn", image)
            commands = []
            for directory in dict.fromkeys(("bin", "sbin", "etc", "usr", "usr/bin", "run", *directories)):
                if directory not in entries:
                    commands.extend([f"mkdir /{directory}", f"sif /{directory} mode 040755",
                                     f"sif /{directory} uid 0", f"sif /{directory} gid 0"])
            for path, source, mode in changes:
                if path in entries:
                    commands.append(f"rm /{path}")
                commands.extend([f'write "{source}" /{path}',
                                 f"sif /{path} mode 0{stat.S_IFREG | mode:o}",
                                 f"sif /{path} uid 0", f"sif /{path} gid 0"])
            debugfs(image, commands)
            run("e2fsck", "-fn", image)
            with image.open("rb") as ready:
                os.fsync(ready.fileno())
            # Keep every previous backup. The hard link retains the complete old inode.
            number = 0
            while True:
                suffix = "" if number == 0 else f".{number}"
                backup = output.with_name(output.name + f".pre-init{suffix}.bak")
                try:
                    os.link(output, backup)
                    break
                except FileExistsError:
                    number += 1
            os.replace(image, output)
            print(f"Upgraded init on {output}; original saved as {backup}")


def persistent(args):
    """Publish a complete seed once. A rebuilt EFI must never replace user data."""
    check_output(args.output)
    if not args.output.exists():
        with tempfile.TemporaryDirectory(prefix="seed-", dir=args.output.parent) as tmp:
            seed = Path(tmp) / "root.img"
            shutil.copyfile(args.rootfs, seed)
            seed.chmod(0o600)
            os.link(seed, args.output)  # fails if another build created it first
        print(f"Initialized persistent disk {args.output}")
    else:
        with args.output.open("rb") as image:
            image.seek(1024)
            sb = image.read(1024)
        if (sb[56:60] != b"\x53\xef\x01\x00" or sb[120:136].rstrip(b"\0") not in (b"AKAOS", b"ANTIGRAVITY")
                or int.from_bytes(sb[4:8], "little") * 1024 != args.output.stat().st_size):
            raise ValueError(f"refusing to use unrelated, unclean or incomplete root image: {args.output}")
        print(f"Using existing persistent disk {args.output}")
        if args.upgrade_init:
            upgrade_init(args.rootfs, args.output)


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
    cmdline = os.environ.get("EFI_CMDLINE", "init=/sbin/init").strip()
    if len(cmdline) > 2047:
        raise ValueError("kernel command line exceeds the EFI loader limit of 2047 ASCII bytes")
    (args.esp_dir / "cmdline.txt").write_text(cmdline + "\n", encoding="ascii")

    with tempfile.TemporaryDirectory(prefix="efi-", dir=args.output.parent) as tmp:
        tmp = Path(tmp)
        disk = tmp / "disk.img"
        fat = tmp / "esp.img"
        # sgdisk supplies both GPT headers, CRCs and a protective MBR.
        partitions = ["--new=1:2048:+64M", "--typecode=1:ef00", "--change-name=1:AkaOSESP"]
        image_size = 96 * MIB
        if args.root_partition:
            # Keep the small boot module in the ESP. The complete stage4 root
            # is writable in place and does not need to fit in low RAM.
            size = args.root_partition.stat().st_size
            if not size or size % MIB:
                raise ValueError("expected a nonempty, MiB-aligned ext2 partition image")
            run("e2fsck", "-fn", args.root_partition)
            image_size = ROOT_OFFSET + size + MIB  # room for the secondary GPT
            partitions += [f"--new=2:{ROOT_OFFSET // 512}:+{size // MIB}M",
                           "--typecode=2:8300", "--change-name=2:AkaOSRoot"]
        with disk.open("wb") as file:
            file.truncate(image_size)
        run("sgdisk", "--clear", *partitions, disk)
        with fat.open("wb") as file:
            file.truncate(ESP_BYTES)
        run("mkfs.vfat", "-F", "32", "-s", "1", "-n", "AKAOS",
            "-h", "2048", fat)
        run("mmd", "-i", fat, "::EFI", "::EFI/BOOT", "::boot")
        for _, target in files:
            run("mcopy", "-i", fat, args.esp_dir / target, "::" + target)
        run("mcopy", "-i", fat, args.esp_dir / "cmdline.txt", "::cmdline.txt")
        with disk.open("r+b") as output, fat.open("rb") as source:
            output.seek(ESP_OFFSET)
            shutil.copyfileobj(source, output)
            if args.root_partition:
                with args.root_partition.open("rb") as root:
                    output.seek(ROOT_OFFSET)
                    shutil.copyfileobj(root, output)
        if args.root_partition:
            run("sgdisk", "--verify", disk)
        os.replace(disk, args.output)
    extra = f", {size // MIB} MiB ext2 root" if args.root_partition else ""
    print(f"UEFI image: {args.output} (GPT, 64 MiB FAT32 ESP{extra})")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    root = commands.add_parser("rootfs")
    root.add_argument("--output", type=Path, required=True)
    root.add_argument("--linux-lib", type=Path, action="append", default=[])
    root.add_argument("--linux-elf", type=Path, action="append", default=[])
    root.add_argument("programs", type=Path, nargs="+")
    root.set_defaults(build=rootfs)
    update = commands.add_parser("install")
    update.add_argument("--image", type=Path, required=True)
    update.add_argument("programs", type=Path, nargs="+")
    update.set_defaults(build=install)
    disk = commands.add_parser("persistent")
    disk.add_argument("--output", type=Path, required=True)
    disk.add_argument("--rootfs", type=Path, required=True)
    disk.add_argument("--upgrade-init", action="store_true",
                      help="update init, initctl, sh and login with a backup; retain local config")
    disk.set_defaults(build=persistent)
    image = commands.add_parser("efi")
    image.add_argument("--output", type=Path, required=True)
    image.add_argument("--esp-dir", type=Path, required=True)
    image.add_argument("--app", type=Path, required=True)
    image.add_argument("--kernel", type=Path, required=True)
    image.add_argument("--rootfs", type=Path)
    image.add_argument("--root-partition", type=Path, help="append a writable ext2 root as GPT partition 2")
    image.set_defaults(build=efi)
    args = parser.parse_args()
    try:
        args.build(args)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"image build failed: {error}\n")


if __name__ == "__main__":
    main()
