#!/bin/sh
# Installs the package in a clean container, as a user would, and starts
# the panel there on a display nobody sees.
#
#   packaging/check-deb.sh FILE.deb [IMAGE]       default image: debian:13
#
# It passes if apt installs the package with its dependencies, the files a
# desktop needs are in their place, the regulator is neither enabled nor
# running, and the panel, with no regulator, is still open after three
# seconds and can draw its page of the fans.
set -eu

deb=$(readlink -f "$1")
image=${2:-debian:13}

docker run --rm -i -v "$deb:/tmp/package.deb:ro" "$image" sh -s <<'INSIDE'
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends /tmp/package.deb libgtk-3-bin \
  procps >/dev/null

test -x /usr/bin/manzolo-cooling
test -x /usr/sbin/manzolo-coolingd
dpkg -s librsvg2-common >/dev/null 2>&1 ||
  { echo "librsvg2-common did not come with the package" >&2; exit 1; }
test -f /usr/share/applications/it.manzolo.Cooling.desktop
test -f /usr/share/icons/hicolor/scalable/apps/it.manzolo.Cooling.svg
test -f /usr/lib/systemd/system/manzolo-cooling.service
test -f /usr/share/polkit-1/actions/it.manzolo.Cooling.policy
grep -q "/usr/sbin/manzolo-coolingd" /usr/share/polkit-1/actions/it.manzolo.Cooling.policy
test -f /usr/share/doc/manzolo-cooling/copyright
ls /usr/share/manzolo-cooling/examples/*.conf >/dev/null
version=$(dpkg-query -W -f='${Version}' manzolo-cooling)
[ "$(manzolo-cooling --version)" = "manzolo-cooling $version" ]
[ "$(manzolo-coolingd --version)" = "manzolo-coolingd $version" ]

# Installed, and left alone: nothing asks systemd to start it, nothing runs.
if find /etc/systemd -name 'manzolo-cooling*' | grep -q .; then
  echo "the package enabled the regulator" >&2
  exit 1
fi
if grep -l -E 'systemctl[^|]* (enable|start) ' /var/lib/dpkg/info/manzolo-cooling.postinst >&2; then
  echo "the package starts the regulator when installed" >&2
  exit 1
fi
if pgrep -f '[m]anzolo-coolingd' >/dev/null; then
  echo "the regulator is running" >&2
  exit 1
fi
test ! -e /etc/manzolo-cooling.conf

broadwayd :5 >/dev/null 2>&1 &
sleep 1
status=0
GDK_BACKEND=broadway BROADWAY_DISPLAY=:5 \
  timeout 3 manzolo-cooling 2>/tmp/errors || status=$?
# 124: still running when the time was up.
if [ "$status" -ne 124 ]; then
  echo "the panel ended by itself (status $status)" >&2
  cat /tmp/errors >&2
  exit 1
fi
if grep -E 'CRITICAL|cannot open display|error' /tmp/errors >&2; then
  exit 1
fi
# With no regulator it looks by itself: the page of the fans is drawn. On
# a display of its own: the first one does not outlive a client that was
# killed.
broadwayd :6 >/dev/null 2>&1 &
sleep 1
GDK_BACKEND=broadway BROADWAY_DISPLAY=:6 \
  timeout 20 manzolo-cooling --snapshot fans /tmp/fans.png 2>/tmp/errors || {
    echo "the panel could not draw its page with no regulator" >&2
    cat /tmp/errors >&2
    exit 1
  }
test -s /tmp/fans.png
. /etc/os-release
echo "ok: manzolo-cooling $version installs and starts on $PRETTY_NAME, the regulator off"
INSIDE
