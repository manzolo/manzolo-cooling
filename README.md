# Manzolo Cooling

The fans, the pump and the temperatures of a desktop PC: a panel to see
them, and a regulator to drive them. C, GLib, GTK3; Linux only.

![Fans and pump, each automatic or by hand](docs/fans.png)

A personal tool, as is: written for one machine (a Corsair Commander Pro
with a custom water loop) and made so that it finds what another machine
has. **Read "Before the regulator is started" before letting it drive
anything.**

## Two programs

- **`manzolo-cooling`, the panel.** It works by itself: with no regulator
  it only looks, and shows the temperatures and the fans as they are.
  Nothing is written anywhere.
- **`manzolo-coolingd`, the regulator.** A service that runs as root, reads
  the temperatures and gives each fan and pump its speed, with or without
  the panel open. **It is installed and not started**: until somebody
  writes its configuration and enables it, the fans stay with who drove
  them before (the BIOS, the controller by itself).

With the regulator running, the panel talks to it on a socket: anyone can
look; root and who is in the group `sudo` can change. What is changed in
the panel is written in the configuration file and is still there after a
restart.

## The panel

- **Fans and pump**: speed and turns of each; automatic or by hand; a name;
  "which one is it?" (full speed for ten seconds, to tell a fan by ear);
  the search for the slowest speed at which a fan still turns; "it is a
  pump"; "stop driving it".
- **Temperatures**, by kind of thing: processor, graphics card, disks (by
  model), memory, motherboard, fan controller; the last half hour drawn.

  ![Temperatures by kind of thing](docs/temperatures.png)
- **Curves**: which speed at which temperature, changed by dragging the
  points.

  ![A curve, its points to drag](docs/curves.png)
- **Lights**, when the machine has some that can be driven: the two
  channels of a Corsair Lighting Node Pro and the two of a Corsair
  Commander Pro. An effect (one colour, rainbow, breathing, ...), one or two
  colours, a speed, a brightness; the device runs it by itself and the
  regulator tells it again at every start. A light nobody has set is not
  touched. Each channel can be given a name, a drawing and its number of LEDs: a strip told of many more LEDs than it has may leave a part of itself deaf, so a channel nobody has counted is taken to have 40. The memory with lights (Corsair Vengeance RGB Pro, DDR4, Intel boards) is looked for only when you ask under "Other hardware"; each module is then a light of its own, whose effect is saved in the module and written again only when it changes. The brightness of an effect with colours of yours is given by dimming the colours, as these devices take their own brightness as on or off. A tab for each device, a line for each light; one button turns every light off, and on again as it was. The lights of the board are not driven.

  ![The lights of each device](docs/lights.png)
- **NVIDIA**: temperature, fan, watts and load of each card, read through
  the library of the driver when there is one.
- **Other hardware**: the regulator itself, on and off with a button; what
  the machine has and is not in use (SATA disks that need the module
  `drivetemp`, the fan chip of the board, fans nobody drives), each with a
  button that does what it takes and, for who prefers, the same thing as
  commands. What takes an administrator asks for the password (pkexec).

The interface is in English and Italian.

## What the regulator does

- It finds what the machine has: the sensors and the fans the kernel shows
  (`/sys/class/hwmon`: a Corsair Commander Pro, the chips of the board,
  NVMe and SATA disks, memory) and the NVIDIA cards.
  `manzolo-coolingd --list` prints all of it.
- A **curve** says which sensors to look at (the hottest counts) and which
  speed goes with which temperature. A **channel** is a fan or a pump:
  automatic on one or more curves (the one that asks for more counts), or
  by hand at a fixed speed.
- Up at once; down only when the lower speed has lasted `down-delay`
  seconds and is at least `down-deadband` points lower.
- A curve with `load=cpu` or `load=gpu` looks ahead: a busy processor or
  card is taken as `load-ahead` degrees hotter, before it is.
- A **profile** moves every curve: `quiet` (5 degrees later), `balanced`,
  `performance` (10 degrees earlier), `full` (everything at 100%).

Safety:

- a curve that cannot read any of its sensors puts its fans at the
  `failsafe` speed (60%);
- a curve whose sensors belong to something that is not in the computer
  (no NVIDIA card, or a driver that does not answer after an update, until
  the restart) is another thing: its fans follow their other curves, and
  go to the `failsafe` speed only if they have none. The fans of the case
  then no longer follow the heat of that card;
- at the `critical` temperature of a curve its fans go to 100%, by hand
  too;
- a channel never goes below its `min`; a channel marked `pump=true` is
  never stopped and never goes below 30%;
- when the regulator stops, or dies, the fans are left at the `failsafe`
  speed and given back to the firmware if it drove them before;
- a configuration file that is wrong is refused, and the one of before
  stays.

## Before the regulator is started

A wrong speed on a pump or on the only fan of a radiator can damage a
machine. The regulator knows temperatures and turns, not what a connector
is plugged into.

- **With no configuration file it does not start**, and touches no fan.
- `manzolo-coolingd --print-config` writes a **draft** for the machine:
  every channel follows the processor and stays at 30% or more, because
  nobody can tell from there which one is a pump. Read it: mark the pumps
  (`pump=true`), delete the channels you do not want driven.
- Only one regulator at a time: stop `fancontrol`, CoolerControl or a
  script of yours first.

**From the panel**: "Other hardware", "Turn the regulator on". It asks
first, writes that draft when there is no configuration, and starts the
service; then mark the pumps under "Fans and pump" (the menu of each fan).
The same by hand:

```sh
manzolo-coolingd --list                                   # what it sees
manzolo-coolingd --print-config | sudo tee /etc/manzolo-cooling.conf
sudoedit /etc/manzolo-cooling.conf                        # pumps, names, curves
manzolo-coolingd --check                                  # is it right, is everything there?
sudo manzolo-coolingd --dry-run                           # what it would do, writing nothing
sudo systemctl enable --now manzolo-cooling
journalctl -u manzolo-cooling -f                          # one line when a speed changes
```

To go back: `sudo systemctl disable --now manzolo-cooling`. After a change
made by hand in the file: `sudo systemctl reload manzolo-cooling`.

An example with a Commander Pro and a water loop is in
[data/examples](data/examples/).

## Install

A Debian package (Debian 13, Ubuntu 26.04 and newer), built by `make deb`:

```sh
sudo apt install ./manzolo-cooling_0.5.6_amd64.deb
```

The panel is in the menu as "Manzolo Cooling". The package neither enables
nor starts the regulator; removing the package stops it.

## Build and test

```sh
sudo apt install build-essential meson ninja-build pkg-config libgtk-3-dev
make test         # no hardware and no root: a machine made of files; the
                  # window too, on a display nobody sees (libgtk-3-bin)
make run          # the regulator saying what it would do, writing nothing
make deb          # the package, built and tested in a clean Debian 13 container
make deb-check    # installed and started in clean Debian 13 and Ubuntu 26.04
```

`manzolo-cooling --snapshot PAGE FILE.png` saves a picture of a page
(`fans`, `temperatures`, `curves`, `lights`, `nvidia`, `more`): the pictures above.

## License

MIT: see [LICENSE](LICENSE). No warranty: you are the one who knows what
your fans and your pump are plugged into.
