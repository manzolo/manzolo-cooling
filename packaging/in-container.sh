#!/bin/sh
# The part of build-deb.sh that runs inside the container: compiles, runs
# the tests (the window too, on a display nobody sees, with the regulator
# on a machine made of files), and puts the installed files in a .deb
# under /out.
set -eu

name=manzolo-cooling
export DEBIAN_FRONTEND=noninteractive

apt-get update -qq
apt-get install -y -qq --no-install-recommends \
  build-essential meson ninja-build pkg-config libgtk-3-dev libgtk-3-bin \
  librsvg2-common adwaita-icon-theme fonts-dejavu-core python3 dpkg-dev >/dev/null

# A copy to work on: the source is mounted read-only.
mkdir /work
tar -C /src --exclude=./build --exclude=./dist --exclude=./.git -cf - . |
  tar -C /work -xf -
cd /work

version=$(sed -n "s/^  version: '\(.*\)',$/\1/p" meson.build)
arch=$(dpkg --print-architecture)
[ -n "$version" ] || { echo "no version in meson.build" >&2; exit 1; }

meson setup /tmp/build --prefix=/usr --buildtype=release -Dstrip=true >/dev/null
meson compile -C /tmp/build
# A package is not made of a program that fails its tests.
meson test -C /tmp/build --print-errorlogs
mkdir -p /out/snapshots
cp -r /tmp/build/snapshots/. /out/snapshots/
chown -R "$HOST_UID:$HOST_GID" /out/snapshots

pkg=/tmp/pkg
DESTDIR=$pkg meson install -C /tmp/build --no-rebuild >/dev/null
install -D -m 644 LICENSE "$pkg/usr/share/doc/$name/copyright"
install -D -m 644 -t "$pkg/usr/share/$name/examples" data/examples/*.conf

mkdir -p /tmp/shlibs/debian
printf 'Source: %s\n\nPackage: %s\nArchitecture: any\n' "$name" "$name" \
  > /tmp/shlibs/debian/control
depends=$(cd /tmp/shlibs && dpkg-shlibdeps -O "$pkg/usr/bin/$name" "$pkg/usr/sbin/${name}d" |
  sed -n 's/^shlibs:Depends=//p')
[ -n "$depends" ] || { echo "no dependencies found" >&2; exit 1; }
# The icon is an SVG: GTK draws it only with this loader, which GTK merely
# recommends, and a system installed without recommends lacks.
depends="$depends, librsvg2-common"

mkdir "$pkg/DEBIAN"
cat > "$pkg/DEBIAN/control" <<CONTROL
Package: $name
Version: $version
Architecture: $arch
Maintainer: Manzolo <manzolo@libero.it>
Installed-Size: $(du -sk --exclude=DEBIAN "$pkg" | cut -f1)
Depends: $depends
Recommends: pkexec | policykit-1
Section: utils
Priority: optional
Homepage: https://github.com/manzolo/manzolo-cooling
Description: fans, pump and temperatures of a desktop PC, to see and to drive
 A panel in C and GTK3 that shows the temperatures of the machine by kind
 of thing (processor, graphics card, disks, memory, board) and its fans,
 and a regulator that gives each fan and pump its speed from curves, with
 profiles, a safe speed when a sensor cannot be read and a minimum a pump
 never goes below.
 .
 The regulator is a service that is installed and NOT started: until
 somebody enables it the panel only looks, and the fans stay with who
 drove them before.
CONTROL

# The service is never enabled nor started by the package: on a machine
# nobody has looked at, a regulator has no business driving fans and pumps.
# A regulator that somebody did start goes on with the new program.
cat > "$pkg/DEBIAN/postinst" <<'SCRIPT'
#!/bin/sh
set -e
if [ "$1" = configure ] && [ -d /run/systemd/system ]; then
  systemctl daemon-reload || true
  if [ -n "$2" ]; then
    systemctl try-restart manzolo-cooling.service || true
  fi
fi
SCRIPT
cat > "$pkg/DEBIAN/prerm" <<'SCRIPT'
#!/bin/sh
set -e
# Leaving for good: the regulator stops, and on its way out it puts the
# fans at the safe speed and gives them back.
if [ "$1" = remove ] && [ -d /run/systemd/system ]; then
  systemctl disable --now manzolo-cooling.service || true
fi
SCRIPT
cat > "$pkg/DEBIAN/postrm" <<'SCRIPT'
#!/bin/sh
set -e
if [ -d /run/systemd/system ]; then
  systemctl daemon-reload || true
fi
SCRIPT
chmod 755 "$pkg/DEBIAN/postinst" "$pkg/DEBIAN/prerm" "$pkg/DEBIAN/postrm"

deb=/out/${name}_${version}_${arch}.deb
dpkg-deb --root-owner-group --build "$pkg" "$deb" >/dev/null
chown "$HOST_UID:$HOST_GID" "$deb"
echo "built $deb"
