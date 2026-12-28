# Manzolo Cooling

A regulator for the fans and the pump of a desktop PC, and a panel to see
and drive them. C, GLib, GTK3 for the panel; Linux only.

Two programs:

- `manzolo-coolingd`, the regulator: a service that runs as root from boot,
  reads the temperatures and gives each fan its speed, with or without the
  panel open;
- `manzolo-cooling`, the panel: fans and pump (automatic or by hand, the
  profile, a name, "which one is it?", the search for the slowest speed at
  which a fan turns), the temperatures by kind of thing with the last half
  hour, the curves to change by dragging their points, the NVIDIA cards,
  and what the machine has that is not in use yet, with the commands to
  turn it on. It
  talks to the regulator on a socket; what is changed there is written in
  the configuration file, and is still there after a restart. Anyone can
  look; root and who is in the group `sudo` can change.

## What the regulator does

- It finds what the machine has, one module for each kind of hardware: the
  sensors of the kernel (`/sys/class/hwmon`, where a Corsair Commander Pro
  and the chips of the board are) and the NVIDIA cards (through the library
  of the driver, when there is one): `manzolo-coolingd --list`.
- A **curve** says which sensors to look at (the hottest one counts) and
  which speed goes with which temperature. A **channel** is a fan or a pump:
  automatic on one or more curves (the one that asks for more counts), or
  by hand at a fixed speed.
- Up at once, down only when the lower speed has lasted `down-delay`
  seconds and is at least `down-deadband` points lower.
- A curve with `load=cpu` or `load=gpu` looks ahead: a busy processor or
  card is taken as `load-ahead` degrees hotter, before it is.
- A **profile** moves every curve: `quiet` (5 degrees later), `balanced`,
  `performance` (10 degrees earlier), `full` (everything at 100%).
- Safety: a curve that cannot read any of its sensors puts its fans at the
  `failsafe` speed; at the `critical` temperature of a curve its fans go to
  100%, by hand too; a channel never goes below its `min`, and a channel
  marked `pump` is never stopped. When the regulator stops, or dies, the
  fans are left at the `failsafe` speed and given back to the firmware if it
  drove them before.

## Configuration

`/etc/manzolo-cooling.conf`; without it every fan that can be driven follows
the processor (`manzolo-coolingd --print-config` writes that as a start).
An example with a Corsair Commander Pro and a water loop is in
[data/examples](data/examples/). After a change:

```sh
manzolo-coolingd --check          # is it right, and is everything there?
sudo systemctl reload manzolo-cooling
```

A file that is wrong is refused and the configuration of before stays.

## Build, test, install

```sh
sudo apt install build-essential meson ninja-build libgtk-3-dev
make test                         # no hardware and no root needed; the window
                                  # too, on a display nobody sees (libgtk-3-bin)
make run                          # the regulator saying what it would do, writing nothing
make build && sudo meson install -C build --no-rebuild
sudo systemctl enable --now manzolo-cooling
journalctl -u manzolo-cooling -f  # one line when a speed changes
```

Only one regulator at a time: stop `fancontrol`, CoolerControl or a script
of yours before starting this one.

MIT license.
