[![ci](https://github.com/FLZ101/mario/actions/workflows/ci.yml/badge.svg)](https://github.com/FLZ101/mario/actions/workflows/ci.yml)

A simple Linux clone for x86.

## Screenshots

**startup**

![](screenshot/20260504-startup.png)

**oksh**

![](screenshot/20260504-oksh.png)

**vim**

![](screenshot/20260504-vim-1.png)

![](screenshot/20260504-vim-2.png)

**nano**

![](screenshot/20260504-nano.png)

**less**

![](screenshot/20260504-less.png)

**python**

![](screenshot/20260506-python-1.png)

![](screenshot/20260506-python-2.png)

![](screenshot/20260506-python-3.png)

**cmatrix**

![](screenshot/20260507-cmatrix.png)

**2048**

![](screenshot/20260507-2048.png)

## Prerequisites

Dependencies for the supported distros are maintained in text files:

- `.github/ci/ubuntu-build-packages.txt`
- `.github/ci/ubuntu-test-packages.txt`
- `.github/ci/fedora-build-packages.txt`
- `.github/ci/fedora-test-packages.txt`

For a **host build**, install both the build and test lists. On Ubuntu:

```
$ sudo apt-get update
$ sudo apt-get install -y $(grep -hEv '^[[:space:]]*#|^[[:space:]]*$' \
    .github/ci/ubuntu-build-packages.txt .github/ci/ubuntu-test-packages.txt)
```

On Fedora:

```
$ sudo dnf install -y $(grep -hEv '^[[:space:]]*#|^[[:space:]]*$' \
    .github/ci/fedora-build-packages.txt .github/ci/fedora-test-packages.txt)
```

For a **container build**, install only the host test/image-generation
dependencies plus `podman`. The build dependencies are installed inside the
container image from the matching `*-build-packages.txt` file.

On Ubuntu:

```
$ sudo apt-get update
$ sudo apt-get install -y podman $(grep -hEv '^[[:space:]]*#|^[[:space:]]*$' \
    .github/ci/ubuntu-test-packages.txt)
```

On Fedora:

```
$ sudo dnf install -y podman $(grep -hEv '^[[:space:]]*#|^[[:space:]]*$' \
    .github/ci/fedora-test-packages.txt)
```

## Build

### 1. Choose host or container build

`make kernel app` and `make` build inside the recorded container when
`.build-env` exists, and directly on the host otherwise.

To build on the host, continue to step 2. If `.build-env` exists from an
earlier container build, switch back first with `make clean-container-env`.

To build in a container:

```
$ make BUILD_IMAGE=ubuntu:26.04 container
```

Available images: `ubuntu:23.10`, `ubuntu:26.04`, `fedora:39`, and
`fedora:45`.

Switching to a different container image cleans the current kernel and app
build outputs first, because they are no longer valid for the new build
environment.

The selected image is recorded in `.build-env`, so later `make container`
calls can omit `BUILD_IMAGE`. With neither `.build-env` nor `BUILD_IMAGE`,
`make container` does nothing.

To switch back to a host build later:

```
$ make clean-container-env
```

### 2. Build kernel and app

```
$ make kernel app
```

or simply:

```
$ make
```

Use `DEBUG=0` and `OPTIMIZE=-O3` when needed:

```
$ make DEBUG=0 OPTIMIZE=-O3 kernel app
```

Host app, image, and test targets create `.venv` and install `requirements.txt`
automatically, including Meson, Ninja, and Jinja2 for the mpv build. Container app
builds create a separate venv under `.venv/build-<image>` using the container's
Python.

## Test

```
$ make test
```

`make test` builds the VBE 1024x768 disk image and runs the shell, TTY, and
GUI tests. Adjust SMP or parallelism:

```
$ make SMP=4 LIT_JOBS=1 test
```

## Run

```
$ make run
```

Other variants:

```
$ make run-gtk
$ make quick-run
$ make quick-run-gtk
```

`make run-gtk` uses QEMU's virtual absolute mouse on framebuffer boots, so
Mario's cursor follows the host pointer at the corresponding guest pixel,
including when the GTK display is scaled. Curses and existing headless GUI
tests retain relative PS/2 input. `GUI-MOUSE-POSITION: x,y` opts a GUI fixture
into GTK-style absolute positioning; do not mix it with `GUI-MOUSE-MOVE`.

Run `btop` in an 80×24 or larger terminal to monitor CPU, memory, processes,
and Ethernet traffic. Press `3` to toggle its network panel if an existing
configuration hides it. The graphical System Monitor's **Network** tab shows
the `eth0` link state, IPv4 address, and receive/transmit totals and rates.
Neither monitor requires an internet connection to report link traffic.
The btop port does not report per-process memory, load averages, GPU, or disk I/O.

`make run-gtk` and `make debug-gtk` use the separate disks built by
`make disk-image-gtk`. Put files in `rd/_ramdisk0-gtk/` at their guest-relative
paths to add or replace them. For example, `rd/_ramdisk0-gtk/etc/profile`
replaces `/etc/profile`, and `rd/_ramdisk0-gtk/usr/share/mario/wallpaper.png`
replaces the wallpaper. Removing an overlay file restores the base file if
one exists. This does not change standard images, quick GTK runs, or tests.
`/dev` is generated separately, and runtime mounts such as `/proc` and `/sys`
hide files placed underneath them.

The QEMU run and debug targets (including GTK, quick, and tmux variants) enable
HDA playback at `/dev/pcm0`. They use PulseAudio when `PULSE_SERVER` is set
and let QEMU choose the host backend otherwise. Use `make run-gtk QEMU_AUDIO=none`
to mute host output while keeping the guest device, or `QEMU_AUDIO=pa` to select
PulseAudio explicitly.

`make run-gtk` and `make debug-gtk` default to `QEMU_NET=nat` for outbound
IPv4 through the host. Other launch targets default to `QEMU_NET=off`.
Use `QEMU_NET=isolated` for an `e1000` without outside access or port forwards.
The GTK login profile starts DHCP and automatic DNS for these two targets.
For other network-enabled targets, after boot run `/sbin/netctl.exe dhcp start`
and `/sbin/netctl.exe dns auto &` in Mario to configure the lease and DNS.
NAT forwards a host loopback port to guest port 22. `QEMU_SSH_PORT=auto` (the
default) uses port 2222 if available or another free port and prints the result
at startup. Set `QEMU_SSH_PORT=2223` to require a particular port or
`QEMU_SSH_PORT=` to disable the forward.
GTK image builds (`make disk-image-gtk`, `make run-gtk`, `make debug-gtk`)
automatically copy your host `~/.ssh/*.pub` (and `~/.ssh/authorized_keys` if
present) into `/root/.ssh/authorized_keys`—generating `~/.ssh/id_ed25519` and
`~/.ssh/id_ed25519.pub` first if `~/.ssh` has no public key yet—and GTK boots
start `sshd` on port 22 so `ssh -p 2222 root@localhost` works out of the box
(override with `MARIO_SSH_AUTHORIZED_KEYS=/path/to/key.pub` or disable with
`MARIO_SSH_AUTHORIZED_KEYS=`). To prompt whether to trust the guest host key
without reading or updating `~/.ssh/known_hosts` (for example if port 2222
previously cached another VM's key), connect with:

```sh
ssh -o UserKnownHostsFile=/dev/null -o StrictHostKeyChecking=ask -p 2222 root@localhost
```

See [network setup and limitations](tests/net/README.md#qemu-network-modes-and-dhcp).

Python supports HTTPS through OpenSSL and trusts the bundled Mozilla roots
in `/etc/ssl/cert.pem` by default. Use `SSL_CERT_FILE` to select another trust
bundle or pass a CA file explicitly for a private endpoint.
See [Python HTTPS requirements](tests/net/README.md#python-https).

The image includes standalone `curl` and GNU `wget` for IPv4 HTTP and HTTPS.
They use the same CA bundle; pass `curl --cacert FILE` or
`wget --ca-certificate=FILE` for a private CA.
Use `ifconfig`, `route -n`, or `netstat -i` / `netstat -rn` for read-only
network status. Configure IPv4 with `/sbin/netctl.exe`.
See [installed network tools](tests/net/README.md#network-tools).

The image also includes OpenSSH `ssh`, `scp`, `sftp`, `ssh-keygen`, `sshd`,
and `sftp-server` for IPv4 SSH and SFTP.
See [OpenSSH setup](tests/net/README.md#openssh).

Open a local MP4 in File Manager, or run `mpv FILE.mp4` from the desktop
terminal. The player accepts one regular file with H.264 video and optional
AAC audio, not URLs or playlists. Use Space to pause, Left/Right to seek, and Q
to quit. The images include Big Buck Bunny demos in `/usr/share/mario-tests/media`.

## Debug

```
$ make debug
```

```
$ ./gdb.sh
```

Other variants:

```
$ make debug-gtk
$ make quick-debug
$ make quick-debug-gtk
```

## Clean

```
$ make clean
$ make clean-all
$ make clean-src
```
