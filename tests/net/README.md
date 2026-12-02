# Network tests

Run `make net-test SMP=1` and `make net-test SMP=2` to exercise IPv4 both with
and without QEMU's `e1000` device. The runner places the compiled fixtures on a
temporary ramdisk and records their C compiler commands in the repository's
`compile_commands.json`. Set `COMPILE_COMMANDS_JSON` to use another path, or
set it to an empty value to disable recording. The loopback runner requires a
success marker and a zero exit status from each fixture. The resolver fixture
overrides `/etc/resolv.conf`
only inside the disposable QEMU snapshot and verifies UDP DNS and the
bundled musl resolver's TCP retry after a truncated reply.

The loopback test covers musl, direct i386 syscalls, legacy `socketcall`,
and zero Ethernet counters when no NIC is installed.
IPv4 fragmentation and reassembly are disabled: the 1500-byte MTU allows
UDP payloads of up to 1472 bytes. Larger datagrams fail with `EMSGSIZE`.

Run the two-minute `TIME_WAIT` expiry check separately, after building the
normal test artifacts:

```sh
PYTHONPATH=tests .venv/bin/python tests/net/boot.py --smp 1 --time-wait
PYTHONPATH=tests .venv/bin/python tests/net/boot.py --smp 2 --time-wait
```

## Ethernet and static IPv4

The Ethernet tests require QEMU's `e1000` (82540EM, PCI `8086:100e`) and
were validated with QEMU 9.2.4. The
socket backend checks ARP, ICMP, UDP, static route selection, link and admin
transitions, and recovery from RX/TX ring pressure. A restricted user-mode
backend checks TCP over loopback-only forwards in both directions. A separate
relay drops the first TCP data segment between two guests and requires a
retransmission of the same bytes. No test uses a public peer or requires TAP.

The driver maps BAR0 at boot and allocates 14 DMA pages: two descriptor pages,
16 RX buffers, and 8 TX buffers of 2048 bytes each. It reserves a descriptor
in each ring to distinguish full from empty. IRQ10/IRQ11 share the existing
AHCI dispatch; the e1000 handler reads its own cause, masks interrupts, and
wakes the worker. The worker owns ring indices, drains at most 16 RX frames
per pass, batches TX doorbells, re-enables interrupts, and rechecks RX before
sleeping. DMA pages stay pinned through machine shutdown, when the worker
masks the NIC and disables RX/TX. There is no hot-plug or physical NIC support.

The normal image installs `/sbin/netctl.exe`. With an explicitly attached NIC,
`netctl.exe status` reports admin state, carrier, address source, and counters.
`netctl.exe up 192.0.2.2/24 192.0.2.1` configures a static address and an
optional on-link gateway; `netctl.exe down` disables routes but preserves
that configuration. The versioned `MARIO_NET_GET` and `MARIO_NET_SET` ioctls
run on an IPv4 socket; addresses are in network byte order, all other fields
are in host byte order, and the probe error is a positive errno. Changes use
Mario's effective-UID check; the current system reports UID 0 for all tasks.

## QEMU network modes and DHCP

Build the kernel and apps (`make kernel app`), then choose `QEMU_NET` for
`make run-gtk` or any of the run/debug variants:

| Mode | Behavior |
| --- | --- |
| `off` | No virtual NIC. Default except for `run-gtk` and `debug-gtk`. |
| `isolated` | `e1000` with restricted QEMU user networking; no outside access or port forwards. |
| `nat` | `e1000` with outbound IPv4 TCP/UDP to hosts reachable from QEMU. Default for `run-gtk` and `debug-gtk`; no TAP setup needed. |

Use NAT for development testing on a trusted network. Mario does not yet
have hardened TCP randomness, so don't use this mode for sensitive traffic.
QEMU's user-mode stack can carry ICMP echo traffic, but Linux hosts must let
QEMU open unprivileged ping sockets. For example:

```sh
sudo sysctl -w net.ipv4.ping_group_range="0 2147483647"
```

Without that setting, `ping 10.0.2.2` and DNS/UDP/TCP still work, but
Internet ping replies are not forwarded.

NAT forwards a host loopback port to port 22 at the guest's default DHCP
address. `QEMU_SSH_PORT=auto` (the default) tries port 2222 and falls back to
an OS-assigned port if it is busy. The launcher prints the bound address and
port at startup. Set `QEMU_SSH_PORT=2223` to require a particular port or
`QEMU_SSH_PORT=` to disable the forward. On images with `/etc/mario-network.sh`
(such as `make run-gtk`), `/etc/initrc` starts `/usr/sbin/sshd` on port 22 using
`/etc/ssh/ssh_host_ed25519_key`, which `rd/make-rd0.py` generates once in the
git-ignored `rd/.ssh-host/` directory when missing so the guest host key stays
stable across boots and rebuilds (`ssh-keygen` only runs at boot if a custom
image omitted the key). Building the GTK image
(`make disk-image-gtk` / `make run-gtk`) automatically installs any public keys
from the invoking user's `~/.ssh/*.pub` and `~/.ssh/authorized_keys` into
`/root/.ssh/authorized_keys` (`0700` / `0600`), generating
`~/.ssh/id_ed25519` (`0600`) and `~/.ssh/id_ed25519.pub` (`0644`) once if
`~/.ssh` has no public key yet; set `MARIO_SSH_AUTHORIZED_KEYS=/path/to/key.pub`
(`:`-separated) to choose explicit public-key files or
`MARIO_SSH_AUTHORIZED_KEYS=` to skip generating/installing host keys.
To prompt whether to trust the guest host key without consulting or modifying
`~/.ssh/known_hosts`:

```sh
ssh -o UserKnownHostsFile=/dev/null -o StrictHostKeyChecking=ask -p 2222 root@localhost
```

GTK boots start the commands below automatically from their rootfs overlay.
On other images, run `/sbin/netctl.exe dhcp start`, then check
`/sbin/netctl.exe dhcp status` for carrier, the leased address, gateway,
remaining lease time and nameservers. Acquisition retries in the background
and never delays boot. `dhcp stop`, `down`, or a static `up` cancels DHCP;
carrier loss drops the lease and carrier recovery starts a fresh discovery.
An infinite lease reports `lease_seconds_left=4294967295`.

DNS is manual by default: enabling DHCP alone never writes `/etc/resolv.conf`.
Run `/sbin/netctl.exe dns auto &` once to opt in to replacing that file.
It polls once per second, publishes changed nameservers by renaming a
completed file, and removes DHCP entries when the lease is lost. Open readers
continue reading the previous file descriptor across atomic replacement, and if
a MarioFS mount returns `EBUSY`, the helper retries on the next poll. Identical
DNS renewals do not rewrite the file. Stop the process before editing it
manually again.

The DHCP test uses a scripted Ethernet peer to exercise silence, NAK,
renewal, route/DNS changes, expiry, link recovery and static override. The
Python test runs the installed guest interpreter with its native socket and
poll support. It checks TCP, UDP, musl DNS, HTTP in both directions and
`asyncio`, with test-only loopback forwards and no public servers.

## Python HTTPS

The installed Python links OpenSSL statically. `getrandom()` and
`/dev/urandom` require `RDRAND` from the CPU or a trusted hypervisor. They
fail with `ENODEV` if the feature is unavailable; Python normally needs a
working entropy source even at startup. Mario's QEMU launch targets use
`-cpu max`; the shell and network runners explicitly enable `RDRAND`.

Standard and GTK images ship a pinned Mozilla CA bundle at `/etc/ssl/cert.pem`,
OpenSSL's default certificate file. Python's default HTTPS context loads it
without configuration. Set `SSL_CERT_FILE` to use another default bundle, or
pass `cafile` to `ssl.create_default_context()` for a private CA. Keep hostname
verification enabled. The bundle's source and refresh instructions are in
[the CA bundle README](../../rd/_ramdisk0/usr/share/doc/ca-certificates/README.md).

The HTTPS test checks the guest UTC clock and that Python loads the packaged
roots by default. It generates a private test CA and checks exact payloads in
both directions without contacting public servers. Python rejects the private
CA with the default trust store, and rejects a wrong hostname and an expired
leaf even with the test CA configured. A separate boot with `RDRAND` disabled
verifies that the random APIs and OpenSSL fail closed.

## Network tools

- Standalone curl 8.23.0 and GNU Wget 1.25.0 are built in `app/usr` and
  installed in `/usr/bin`. Both link Mario's OpenSSL statically and use
  `/etc/ssl/cert.pem` for public roots. The supported download modes are IPv4
  HTTP and HTTPS. curl builds only those protocols and omits proxy support;
  Wget's native FTP code is not part of the tested port.
- Toybox 0.8.9 enables `host`, `nc` (`netcat`), `ping`, `traceroute`, and
  HTTP-only `toybox wget`. Plain `wget` runs GNU Wget. Toybox TLS stays
  disabled; use the standalone tools for verified HTTPS. Raw sockets are
  limited to IPv4 ICMP, and IPv6, Linux network ioctls, netlink, and
  `/proc/net` remain unavailable. `ip` and `arp` are not installed. The
  net-tools port below provides read-only `ifconfig`, `route -n`, and
  `netstat -i`. Additional applets such as the FTP, Telnet and time clients
  and network daemons remain untested and disabled.
- The sbase UDP TFTP client at `/usr/bin/sbase/tftp` uses `poll()` for
  deadlines because Mario does not implement `SO_RCVTIMEO`. A local fixture
  verifies downloading. The pinned ubase has no IPv4 socket utilities to
  enable.
- The net-tools 2.10 port reuses the upstream display code with a read-only
  Mario backend instead of `/proc/net/dev`, `/proc/net/route`, and Linux
  network ioctls. `ifconfig` shows active interfaces; `ifconfig -a` includes
  a down `eth0`, and `ifconfig eth0` and `ifconfig lo` select one interface.
  `netstat -i` shows packet counts, and `route -n` and `netstat -rn` show
  numeric IPv4 routes. Ethernet routes are shown only when the interface is
  up, has carrier, and has an address. Loopback counters and route usage
  counters are unavailable. Configuration still uses `/sbin/netctl.exe`.
  Socket lists and route/interface changes are rejected. `arp` is not
  installed because Mario does not expose the neighbor cache.

The tools test uses local fixtures to compare exact HTTP, verified HTTPS,
and TFTP payloads, and checks DNS failures, a refused connection, an untrusted
CA, and a wrong hostname. It also checks interface addresses, packet and
byte counters, and numeric routes after DHCP and static configuration, with
the interface down, and without a NIC. It does not require public access.

## OpenSSH

The normal and GTK images include OpenSSH Portable 10.6p2 `ssh`, `scp`,
`sftp`, `ssh-keygen`, `sshd`, `sshd-session`, `sshd-auth`, and `sftp-server`.
Configure an IPv4 address, then use
`ssh user@host`, `scp`, or `sftp` for outbound connections. Run
`ssh-keygen -t ed25519` to create a key in
`/root/.ssh`; install only the `.pub` file on the remote server and verify
its host key before accepting it. MarioFS and ext2 preserve the private
key's file mode. Do not use FAT for private keys: it cannot store Unix
permissions. Mario runs every process as root, so file modes do not isolate
keys from other processes. Use a passphrase and treat the guest as a trusted
single-user environment. To keep keys across boots, save them on a persistent
ext2 volume and select them with `ssh -i`; the root ramdisk and QEMU snapshot
writes are temporary. Key generation and connections require the same
hardware entropy source as HTTPS.

The installed-tools test checks the client settings, `scp` and `sftp`
usage, generates an Ed25519 key, and reads it back with `ssh-keygen -y`.
`tests/net/ssh.py` boots a restricted QEMU guest with loopback `hostfwd` and
`guestfwd` on port 22, runs `/etc/initrc` to start `sshd` with the image's
persisted Ed25519 host key, and verifies `root` public-key command and
interactive PTY
logins, strict host-key and unauthorized-key rejections, and `scp` / `sftp`
transfers without requiring an OpenSSH client on the CI host.

## Network monitors

btop and System Monitor read the versioned `MARIO_NET_GET_STATS` ioctl on an
IPv4 socket. The network worker samples link state, IPv4 configuration, and
64-bit Ethernet byte totals together. Totals count accepted receive frames
and successfully completed transmit frames, using driver lengths without
the Ethernet checksum. They exclude loopback traffic and are not IP payload
counts. The original `MARIO_NET_GET` status ABI is unchanged.

The Ethernet fixture checks that both byte totals advance across a UDP
exchange. The monitor test acquires a DHCP lease over restricted QEMU user
networking and verifies that btop displays nonzero receive/transmit totals
and that System Monitor collects the same interface's address and counters.
