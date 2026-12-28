#!/usr/bin/python3 -I
# Info never makes GPU work of its own (info-env.h, info-gpu.h): vibeos-info links no OpenGL, EGL or Vulkan loader
# and calls nothing that makes a GL or Vulkan context, a device or a GL area. GTK draws its window as every app's;
# a context made besides, only to ask the driver for the GPU's name, hung the Galaxy S22's GPU before the window
# showed (12-28).
#
# usage: test-info-no-gpu.py VIBEOS-INFO
import os
import re
import shutil
import subprocess
import sys

# the libraries that would give it its own context
LIBRARIES = re.compile(r'^lib(epoxy|EGL|GL|GLX|GLESv1_CM|GLESv2|OpenGL|vulkan|gbm)\.so')
# the calls that make one, or GPU work through one
CALLS = re.compile(r'^(gdk_display_create_gl_context|gdk_display_prepare_gl|gdk_surface_create_gl_context'
                   r'|gdk_gl_context_|gdk_vulkan_context_|gdk_display_create_vulkan_context'
                   r'|gdk_surface_create_vulkan_context|gtk_gl_area_|gsk_gl_renderer_|gsk_vulkan_renderer_'
                   r'|gsk_ngl_renderer_|epoxy_|gl[A-Z]|egl[A-Z]|glX[A-Z]|vk[A-Z]|gbm_|drmIoctl|drmCommand)')


def main():
    exe = sys.argv[1]
    readelf = shutil.which('readelf')
    if not readelf:
        print('no readelf: skipped')
        sys.exit(77)
    dynamic = subprocess.run([readelf, '-W', '--dynamic', exe], capture_output=True, text=True, check=True).stdout
    needed = re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', dynamic)
    symbols = subprocess.run([readelf, '-W', '--dyn-syms', exe], capture_output=True, text=True, check=True).stdout
    # every dynamic symbol, not only the undefined ones: a library's variable the program reads (libepoxy's function
    # pointers, epoxy_glGetString) is copied into the program and shows as its own
    names = set()
    for line in symbols.splitlines():
        fields = line.split()
        # Num: Value Size Type Bind Vis Ndx Name
        if len(fields) >= 8 and fields[0].endswith(':') and fields[0][:-1].isdigit():
            names.add(fields[7].split('@')[0])
    if not needed or not names:
        print(f'{exe}: no dynamic section read', file=sys.stderr)
        sys.exit(1)
    errors = [f'links {n}' for n in needed if LIBRARIES.match(n)]
    errors += [f'uses {s}' for s in sorted(names) if CALLS.match(s)]
    for e in errors:
        print(f'{os.path.basename(exe)} {e}', file=sys.stderr)
    if errors:
        sys.exit(1)
    print(f'{len(needed)} libraries, {len(names)} dynamic symbols: none for a GPU context of its own')


main()
