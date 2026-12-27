#!/usr/bin/env python3
"""Compile the native US keyboard layout into a self-contained XKB keymap."""
import ctypes
import json
from pathlib import Path
import sys

xkb = ctypes.CDLL('libxkbcommon.so.0')
xkb.xkb_context_new.argtypes = [ctypes.c_int]
xkb.xkb_context_new.restype = ctypes.c_void_p
xkb.xkb_keymap_new_from_names.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int]
xkb.xkb_keymap_new_from_names.restype = ctypes.c_void_p
xkb.xkb_keymap_get_as_string.argtypes = [ctypes.c_void_p, ctypes.c_int]
xkb.xkb_keymap_get_as_string.restype = ctypes.c_void_p
xkb.xkb_keymap_unref.argtypes = [ctypes.c_void_p]
xkb.xkb_context_unref.argtypes = [ctypes.c_void_p]
libc = ctypes.CDLL(None)
libc.free.argtypes = [ctypes.c_void_p]
context = xkb.xkb_context_new(0)
if not context:
    sys.exit('cannot create XKB context')
names = (ctypes.c_char_p * 5)(b'evdev', b'pc105', b'us', None, None)
keymap = xkb.xkb_keymap_new_from_names(context, names, 0)
if not keymap:
    sys.exit('cannot compile the US XKB layout')
text = xkb.xkb_keymap_get_as_string(keymap, 1)
if not text:
    sys.exit('cannot serialize XKB keymap')
content = ctypes.string_at(text).decode('ascii')
path = Path(sys.argv[1])
path.parent.mkdir(parents=True, exist_ok=True)
path.write_text('/* Generated US layout with no runtime XKB data dependency. */\n'
                'static const char seat_keymap[] =\n' +
                '\n'.join(json.dumps(line + '\n') for line in content.splitlines()) + ';\n')
libc.free(text)
xkb.xkb_keymap_unref(keymap)
xkb.xkb_context_unref(context)
