"""Additional userland for the opt-in Stage4 Hyprland image."""
from pathlib import Path
import sysconfig


# Use only programs installed in the guest. Avoid the host's personal config
# and the upstream example's optional launchers, Xwayland and wallpaper files.
CONFIG = """hl.monitor({ output = "", mode = "preferred", position = "auto", scale = 1 })
hl.config({
    debug = { enable_stdout_logs = true },
    xwayland = { enabled = false },
    misc = {
        disable_hyprland_logo = true,
        disable_splash_rendering = true,
        disable_hyprland_guiutils_check = true,
    },
    animations = { enabled = false },
    decoration = { blur = { enabled = false }, shadow = { enabled = false } },
})
hl.bind("SUPER + Return", hl.dsp.exec_cmd("/usr/bin/wayland-demo"))
hl.bind("SUPER + M", hl.dsp.exit())
"""


def install_hyprland(tree, install, binary, hyprland_build, aquamarine_lib, launcher):
    files = set()

    def data(source, target=None):
        files.add(str(install(source, target).relative_to(tree)))

    def write(name, contents):
        path = tree / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(contents)
        files.add(name)

    # GLVND loads the vendor library at runtime. Mesa in turn loads the
    # GBM backend and DRI drivers, so ldd on Hyprland alone misses these.
    programs = ('/usr/bin/Hyprland', '/usr/bin/hyprctl', '/usr/bin/start-hyprland',
                '/usr/lib/libEGL_mesa.so.0', '/usr/lib/gbm/dri_gbm.so',
                '/usr/lib/dri/swrast_dri.so', '/usr/lib/dri/kms_swrast_dri.so',
                '/usr/lib/dri/virtio_gpu_dri.so')
    resources = ('/usr/share/glvnd/egl_vendor.d/50_mesa.json',
                 '/usr/share/drirc.d/00-mesa-defaults.conf',
                 '/usr/share/fonts/TTF/DejaVuSans.ttf',
                 '/usr/share/fonts/TTF/DejaVuSansMono.ttf',
                 '/usr/share/X11/locale/compose.dir', '/usr/share/X11/locale/locale.alias',
                 '/usr/share/X11/locale/locale.dir', '/usr/share/X11/locale/en_US.UTF-8/Compose')
    directories = ('/usr/share/X11/xkb', '/usr/share/icons/Adwaita/cursors',
                   '/usr/lib/locale/C.utf8')
    missing = [p for p in (*programs, *resources) if not Path(p).is_file()]
    missing.extend(p for p in directories if not Path(p).is_dir())
    if missing:
        raise RuntimeError('missing Stage4 Hyprland host files: ' + ', '.join(missing))
    for source in programs:
        if hyprland_build and source == '/usr/bin/Hyprland':
            lib = aquamarine_lib.absolute()
            if lib.name != 'libaquamarine.so.15':
                raise ValueError(f'expected the patched libaquamarine.so.15, got {lib}')
            binary(lib, '/opt/hyprland/lib/' + lib.name, manifest=files)
            binary(hyprland_build.resolve(), '/opt/hyprland/Hyprland', manifest=files,
                   library_path=lib.parent, skip_library=lib.name)
            binary(launcher, source, manifest=files)
            binary(launcher, '/usr/bin/hyprland-stage4', manifest=files)
        else:
            binary(source, manifest=files)
    for source in resources:
        data(source)
    for directory in directories:
        root = Path(directory)
        for source in sorted(root.rglob('*')):
            if source.is_file():
                data(source)
                # On Arch the compiled XKB root is versioned, and X11/xkb
                # is a symlink. The guest needs real files at both locations.
                if directory == '/usr/share/X11/xkb' and root.resolve() != root:
                    data(source, root.resolve() / source.relative_to(root))

    write('usr/share/icons/default/index.theme', '[Icon Theme]\nInherits=Adwaita\n')
    write('etc/fonts/fonts.conf', """<?xml version="1.0"?>
<fontconfig>
    <dir>/usr/share/fonts</dir>
    <cachedir prefix="xdg">fontconfig</cachedir>
</fontconfig>
""")
    config = CONFIG
    if hyprland_build:
        install_kitty(binary, data, files)
        config += 'hl.bind("SUPER + T", hl.dsp.exec_cmd("/usr/bin/kitty -o linux_display_server=wayland -o shell_integration=disabled /bin/bash"))\n'
        # Let Hyprland supply the actual socket name to the demo client.
        config += '''hl.bind("Escape", hl.dsp.exit())
hl.on("hyprland.start", function()
    hl.exec_cmd("/usr/bin/wayland-demo > $XDG_RUNTIME_DIR/demo.log 2>&1")
end)
'''
    write('etc/hypr/hyprland.lua', config)
    write('usr/share/hypr/hyprland.lua', config)
    (tree / 'etc/hyprland.files').write_text('\n'.join(sorted(files)) + '\n')


def install_kitty(binary, data, files):
    # GLFW loads Wayland EGL and desktop GL at runtime. Kitty embeds Python
    # and imports extensions beyond the base Stage4 subset.
    for source in ('/usr/bin/kitty', '/usr/bin/kitten',
                   '/usr/lib/kitty/kitty/fast_data_types.so',
                   '/usr/lib/kitty/kitty/glfw-wayland.so', '/usr/lib/libGL.so.1',
                   '/usr/lib/libwayland-egl.so.1', '/usr/lib/libwayland-cursor.so.0'):
        binary(source, manifest=files)
    modules = Path(sysconfig.get_config_var('DESTSHARED'))
    for name in ('termios', '_posixsubprocess', '_hashlib', '_hmac', '_blake2', '_bz2',
                 '_lzma', '_zstd', 'mmap', '_ctypes'):
        module = modules / (name + sysconfig.get_config_var('EXT_SUFFIX'))
        if module.is_file():
            binary(module, modules / (name + '.so'), manifest=files)
    data('/usr/share/terminfo/x/xterm-kitty')
    for source in sorted(Path('/usr/lib/kitty').rglob('*')):
        if source.is_file() and '__pycache__' not in source.parts and source.suffix != '.so':
            data(source)
