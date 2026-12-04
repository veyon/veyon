# Patches for system libraries

Patches for distributions that build Veyon against system libraries instead of the bundled
copies in `3rdparty/`.

## libvncserver-0.9.15-socket-ops.patch

Veyon Master runs TLS inside libvncclient through its socket transport hooks
(`rfbSocketOps`, `rfbClientSetSocketOps()`). The hooks are part of upstream LibVNC after
0.9.15 (commits 7f88f91f and ef2d0393), but not of a release yet.

When Veyon is built with `WITH_BUNDLED_LIBVNC=OFF` against a libvncclient without these
hooks, the bundled libvncclient is built and used instead. To use the system library,
apply this patch to the libvncserver 0.9.15 package (`patch -p1`, e.g. as a quilt patch in
Debian or as `%patch` in an RPM spec file). The patch:

- only adds the hooks; without custom hooks libvncclient behaves exactly as 0.9.15;
- keeps the ABI: the new `sockOps` member is appended to the end of `rfbClient`, which the
  library allocates itself;
- is also available as branch `socketops-0.9.15` of https://github.com/veyon/libvncserver.

Veyon detects a patched library automatically at configure time.
