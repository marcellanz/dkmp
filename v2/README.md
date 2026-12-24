# DKM on Linux 7.4

A port of the 1999 diploma thesis *DKM, Distributed Kernel Multiprocessing* (in the parent
directory: `DKM_Technischer_Bericht.pdf`, sources under `src/`) to a current Linux kernel,
including the third stage that the thesis describes but did not build: processes started on
one node really run on another.

- `thesis/dkm-2026.pdf` — the thesis, rewritten for this implementation.
- `kernel/linux-7.4_dkm.patch` — the kernel change (against commit `36727e33d`, 7.4-rc6).
- `web/` — the browser demo: five nodes in one page, each of which can be crashed, with four
  guided use cases, and both theses to read online.

Nothing under `../src` or the original report was changed.

## What it does

```
node1 # mandel                         node2
  execve("/bin/mandel")
    kernel asks ikcd, ikcd asks csd:   "node2 is the best node"
    kernel -> ikcd -> network -------> ikcd forks, child becomes a
  the task turns into a                "distributed task" and execs mandel
  shadow task: no program,
  no CPU, but it keeps the pid,   <--- write(1, ...) on a "remote file"
  the terminal and the files           is sent to the shadow task,
  and writes to the terminal           which does it
  ^C -> SIGINT to the shadow ------->  kill(SIGINT)
  exits with the same status   <-----  exit status
```

Four programs in the guest are registered for distribution (`/etc/dkm/reg_apps.rc`):
`whereami`, `mandel`, `matrix` (a screen saver of falling symbols) and `dcat`. Everything else runs where it is started.

## Layout

| Path | Contents |
|---|---|
| `kernel/` | the patch, copies of the three new kernel files, `dkm_tiny.config` |
| `include/` | `cs.h`, `ikc.h`, `dkmctl.h`, a copy of the kernel's `linux/dkm.h` |
| `csd/` | capability and system information daemon (database, protocol, collector, arbiter) |
| `ikcd/` | inter kernel communication daemon |
| `csm/` | command line client for the csd database |
| `demo/` | `whereami`, `mandel`, `matrix`, `dcat`, `burn`, `dkmtest` |
| `rootfs/` | `init` and the lists the initramfs is built from |
| `scripts/` | `setup.sh`, `build.sh`, `vhub.py`, `cluster.py`, `test.py`, `web-check.sh`, `export-patch.sh`, `results2tex.py` |
| `web/` | browser demo, vendored emulator, `images/` (bzImage + initramfs) |
| `thesis/` | LaTeX source, PDF, and in `data/` the test results it was built from |

## Tasks

Everything below is also a task ([taskfile.dev](https://taskfile.dev), `Taskfile.yml`):

```sh
task --list
task setup build     # first time
task up              # three nodes under QEMU
task demo            # start a cluster and show one program being distributed
task run -- 1 "whereami"
task console -- 1
task test            # function tests
task web             # serve the browser demo on port 8080
task web:test        # the cluster in the browser emulator, under Node.js
task web:check       # the page itself in headless Chromium
task thesis          # typeset thesis/dkm-2026.pdf from the last test run
task thesis:pages    # draw the pages of both theses for the web page
```

## Build

Written for the sbx sandbox this was developed in (Debian 13, arm64, no KVM); any Linux
machine with an i686 cross compiler will do.

```sh
scripts/setup.sh        # tools, musl + busybox for the guest, kernel clone with the patch
scripts/build.sh        # kernel, daemons, initramfs; copies both images to web/images/
```

The kernel is `tinyconfig` plus `kernel/dkm_tiny.config`: a uniprocessor Pentium-class i386
kernel with a serial console, an initramfs, `/proc`, IPv4/UDP with multicast and an NE2000
PCI network card. The same two files, `bzImage` and `initramfs.cpio.gz`, are used by QEMU
and by the browser.

The kernel tree is a clone on the local disk on purpose. A checkout on a Mac may have CRLF
line endings and sits on a case-insensitive file system; the kernel builds with neither.

## Run under QEMU

```sh
scripts/cluster.py up -n 3            # hub + three nodes in the background
scripts/cluster.py run 1 "whereami"   # one command on node1
scripts/cluster.py console 1          # interactive console, Ctrl-] to leave
scripts/cluster.py hub "drop 20 7876" # lose 20 % of the ikcd datagrams
scripts/cluster.py down
scripts/test.py                       # the function tests (about 5 minutes)
```

`test.py` runs 42 checks in seven groups: discovery, capabilities, the kernel-ikcd
interface, distribution by load, transparency (files, pipes, terminal, signals, exit
status), 20 % packet loss, and throughput. The thesis lists them with their results.

Each node is one `qemu-system-i386` process (TCG, no KVM needed) with `dkm.node=N` on the
kernel command line; node N is `nodeN`, 10.0.0.N. `vhub.py` is the Ethernet hub between them.

From the Claude Code prompt in the sandbox, prefix a command with `!`:

```
! dkmp/v2/scripts/cluster.py up -n 3
! dkmp/v2/scripts/cluster.py run 1 "csm node1 set .config.force_node node2; whereami"
```

Things to try on a console:

```sh
cat /proc/dkm                 # ikcd, counters, shadow tasks
whereami                      # where does it run?
burn 30 & sleep 6; whereami   # a loaded node sends it away
mandel -r 50                  # then Ctrl-C
matrix                        # falling symbols, computed elsewhere; Ctrl-C ends it
echo hello | dcat             # stdin and stdout cross the network
csm node1 tree .alive         # what node1 knows about the others
csm node1 set .config.force_node node2   # pin placement (del to undo)
csm node1 set .config.ikcd out=1 repeat=5000   # the queues of node1's ikcd (del: defaults)
```

An ikcd asks its csd for `.config.ikcd` once a second and changes its queues while it runs:

| Setting | Meaning | Default | Range |
|---|---|---|---|
| `out` | outgoing queues, each with a worker of its own | 3 | 1 to 8 |
| `in` | workers on the incoming queue | 3 | 1 to 8 |
| `repeat` | ms after which an unanswered request is repeated | 1000 (1999: 5000) | 100 to 10000 |
| `room` | requests the incoming queue holds; what finds no room is dropped, and the sender repeats it | 0, any number | 0 to 1000 |

Requests about one process stay in order when the number of queues changes: a new one joins the
queue that still holds an earlier one.

## Browser demo

`web/` is a static site, published at <https://marcellanz.github.io/dkmp/> with
`scripts/publish-pages.sh` (`task web:publish`), which publishes what is committed. It has to
be served over HTTP:

```sh
python3 -m http.server 8080 --bind 0.0.0.0 -d web
```

- On the Mac: run that in `dkmp/v2` and open <http://localhost:8080>. The files are on the
  host, no sandbox needed.
- From the sandbox: run it there, then on the host
  `sbx port publish claude-dkmp 8080:8080` and open <http://localhost:8080>.

Four use cases run at the press of a button. They reset the cluster, type the commands, and wait
until each effect has been seen (`dkm-scenarios.js`):

1. **A program runs somewhere else.** `matrix`, started on node1 and pinned to node2; every
   frame crosses the wire.
2. **matrix on every node, none at home.** Each node's `matrix` is computed by the next node, node5's
   by node1: five screens, and every cable is busy.
3. **A bad network.** Six file copies while every fifth packet is lost: the queues jam, requests
   are repeated, and the checksums still agree. Runs with the queue settings chosen on the page.
4. **Full load, two crashes, recovery.** node1 to node3 keep three jobs each going, whatever the
   speed of the computer, until every node has a load of 0.3. The work
   spreads over all five nodes, node4 and node5 crash under it. The others drop them and carry on;
   restarted, they are given work again. Shadow tasks whose program died wait forever and are
   removed with `kill -9`.

The tabs at the top open the two theses as they are laid out on paper, with a table of contents
and text that can be searched. `scripts/thesis-pages.py` draws the pages into `web/thesis/`; run
it after typesetting. The report of 1999 was printed with bitmap fonts, which are replaced by the
outlines of the same fonts on the way.

The page boots five nodes in the [v86](https://github.com/copy/v86) emulator, connects
their network cards through `dkm-hub.js` and decodes the DKM packets that pass
(`web/screenshot.png` shows it after `mandel` was started on node1 and ran on node2). It shows:

- the load of each node, from the hello packets; scrolled down, in one row under the controls;
- the queues and workers inside each ikcd. The numbers come from the daemons themselves:
  started with `-m` (kernel command line `dkm.monitor`), an ikcd sends the state of its
  queues to the multicast group twice a second (UDP 7877). The hub adds which requests it
  has seen leave without a response, and how often they were repeated. "heavy I/O" together
  with packet loss makes the queues fill (`web/screenshot-congested.png`). The settings above
  can be changed for all nodes; the page puts them into each csd over the network, so it does
  not matter whether a console is busy;
- the network, always at the bottom of the window: the wire with a slider for the packet loss (0 to
  30 %, finer at the lower end), and next to it the packets, field by field, in the layout of the
  packet figures in the thesis; click a line in the list of messages to look at that packet;
- a list of every request between the kernels;
- controls that type commands into the console of the node chosen under "on", among them
  an endless `while true; do whereami | dcat; done` and a button that sends Ctrl-C;
- a crash button per node: the machine stops dead and its cable with it. The other nodes
  notice only by its silence, and anything they had running there hangs, which is the
  missing failure detection listed under Limits. Restart is a cold boot.

The falling symbols in the background (`dkm-rain.js`) come in five bands, node1 on the left. They
always fall, also when nothing runs. The more requests and responses a node's ikcd sends, and the
higher its load, the denser, brighter and faster its band falls; the band of a crashed node goes
dark. They fall behind the theses, too.

Each node keeps its network address when it is restarted, as a real card would. v86 draws a new
one at every boot; the others would send to the old address until their ARP entry expired.

Three checks exist for it: `node web/test/v86-cluster.cjs` runs the same emulator, images
and hub without a browser, `web/test/browser-check.cjs` drives the page in headless Chromium, and
`web/test/scenarios-check.cjs` runs the use cases and opens the theses there.

The nodes put their network card into promiscuous mode at boot. Under QEMU that changes
nothing; v86's NE2000 does not deliver multicast frames otherwise, and the nodes would
not hear each other's hello packets.

## Limits

This is a thesis prototype brought forward, not a product.

- The protocol between nodes is plain UDP without authentication. A node does what any
  other node asks. Use it on an isolated network only.
- Forwarded to the origin node: `open`, `read`, `write`, `close`, `lseek`, terminal
  `ioctl`s, signals, exit status; uid/gid and the host name are carried over. Not forwarded:
  `mmap` of origin files, directory listings, `poll` on remote files, sockets, System V IPC,
  `chdir`, `stat` by path. `getpid()` returns the pid on the remote node.
- A child forked by a distributed process runs on the remote node and shares its parent's
  files, but has no shadow task of its own.
- Ctrl-Z stops the remote process, but the shell on the origin node is not told.
- There is no failure detection. If the remote node dies, the shadow task waits forever;
  if the origin node dies, the remote process is killed at its next forwarded operation.
  A node that was restarted takes part again as soon as it has announced itself.
- The binary has to exist on the remote node under the same path (the csd checks this).

## Third-party files

`web/vendor/v86` (BSD-2-Clause), `web/vendor/bios` (SeaBIOS, LGPLv3), `web/vendor/xterm`
(MIT) and the busybox binary inside the initramfs (GPLv2) are unmodified upstream builds;
`setup.sh` shows where each comes from.
