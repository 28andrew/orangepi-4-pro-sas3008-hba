# LSI SAS3008 HBA on the Orange Pi 4 Pro (Allwinner A733)

<img src="img/hardware.jpg" width="600">

I wanted a cheap low-power NAS out of five free 4TB SAS drives, so I hung a
server HBA off an Orange Pi 4 Pro's M.2 slot. It did not work out of the box.
It took three separate fixes: a PCIe link-training workaround, building kernel
modules the vendor kernel doesn't ship, and a small patch to `mpt3sas` itself.
Writing it all down here because I found almost nothing about SAS HBAs on this
board while debugging, and every piece of this generalizes to other PCIe
devices on the A733.

## Hardware

- Orange Pi 4 Pro (Allwinner A733), vendor Ubuntu 22.04 image, kernel `5.15.147-sun60iw2`
- M.2 M-key extension cable out of the board's M.2 slot
- Xiwai NGFF M.2 M-key → PCIe x16 slot adapter/riser, powered from SATA power
- Supermicro AOC-S3008L-L8E (LSI/Broadcom SAS3008, same silicon as a 9300-8i), flashed to IT mode
- 5x HGST HUS724040ALS640 (4TB 7.2k SAS)

The HBA is an x8 card but the A733 only has a single lane, so it runs at x1.
The riser powers the card from SATA; the M.2 slot only carries the PCIe
signals. This part of the setup was never the problem, for what it's worth.

## What's in this repo

```
overlay/pcie-gen1.dts                   device tree overlay forcing the PCIe link to Gen1
patches/mpt3sas-msi-fallback.patch      the mpt3sas MSI fix (applies to a 5.15 tree)
patches/mpt3sas-ioc-temp-hwmon.patch    optional: expose the HBA temperature via hwmon/sensors
patches/md-Makefile-dm-builtin.patch    only needed if you also build dm-mod out of tree
dkms/mpt3sas-sunxi-1.0/                 DKMS package: mpt3sas + deps + irq_poll shim
dkms/md-crypt-sunxi-1.0/                DKMS package: md/raid456/dm-crypt (kernel lacks those too)
tools/mpt3sas-ioc-temp.c                standalone HBA temperature reader (no kernel changes)
```

The DKMS directories contain the build glue (dkms.conf, Makefiles, and the
irq_poll shim, which is original code). The actual driver sources come from
the vendor kernel tree already on your board — copy them in as described
below. That keeps this repo small and means you're building exactly the
source that matches your kernel.

## Problem 1: the card doesn't enumerate at all

Fresh boot, and `lspci` shows only the root port:

```
00:00.0 PCI bridge: Device 1f6d:abcd (rev 01)
```

No endpoint. dmesg has this from the platform PCIe driver:

```
sunxi:pcie-rc-6000000.pcie:[ERR]: Speed change timeout
sunxi:pcie-rc-6000000.pcie:[INFO]: PCIe speed of Gen1
```

That second line is a lie, and it cost me some time. If you go read the
driver source (`bsp/drivers/pcie/pcie-sunxi-rc.c` in the Orange Pi kernel
tree), the init sequence is: toggle PERST#, wait for link up, then attempt a
speed change to whatever `max-link-speed` says. The link-up wait prints
`pcie link up success` when it works and *silently times out* when it
doesn't. The speed change then runs unconditionally, also times out (no
link, obviously), and prints "PCIe speed of Gen1" as its failure fallback.
So the log reads like the link came up at Gen1. It never came up at all.

You can confirm from the root port's own registers:

```
$ sudo lspci -vvv -s 00:00.0 | grep -E 'LnkSta:|DownstreamComp'
LnkSta: Speed 2.5GT/s (downgraded), Width x1 (ok)
        TrErr- Train- SlotClk+ DLActive- ...
DownstreamComp: Link Down - Present
```

`DLActive-` means no data link. "Link Down - Present" means the PHY's
receiver detect sees termination on the far end, i.e. the card is there and
powered, but LTSSM training never completes. So it wasn't power, wasn't
PERST#, wasn't the riser being dead.

Two things I ruled out before fixing it, both worth doing if you're in a
similar hole:

- `echo 1 > /sys/bus/pci/rescan` minutes after boot: no change. If the
  problem were "card wasn't ready when the bus got scanned" (a real thing —
  there's a known RockPro64 + SAS3008 case that needed a 575ms scan delay),
  a late rescan would find it. It didn't, because the *link* was down, not
  just the scan too early.
- Unbind/rebind the platform driver
  (`echo 6000000.pcie > /sys/bus/platform/drivers/sunxi-pcie/unbind`, then
  `bind`). This re-runs the whole init including PERST#, nine minutes after
  the card powered on. Identical failure. That kills the timing theory
  completely.

### Fix: force Gen1 in the device tree

The DT node for the M.2 slot (`/soc@3000000/pcie@6000000`) had
`max-link-speed = <3>`. There's a known issue on this board (see the
[orangepi-4-pro-nvme-fix](https://github.com/CarterPerez-dev/orangepi-4-pro-nvme-fix)
repo) where some devices fail to enumerate unless you drop it to Gen1.

The non-obvious part is *why* that helps when the failure is initial
training (which always starts at 2.5GT/s regardless of the cap): this
driver writes `max-link-speed` into the LNKCAP "Supported Link Speeds"
field of the DesignWare core, which changes the data rates advertised in
the TS1/TS2 training sets. Some endpoint/PHY combinations apparently choke
on the Gen3 advertisement during initial training. Cap it at Gen1 and the
link comes straight up. Looks like an A733 PHY erratum; NVMe drives that
misbehave the same way are what got the workaround discovered.

You don't need to touch the stock DTB. The Orange Pi u-boot script applies
user overlays from `/boot/overlay-user/`:

```
dtc -@ -I dts -O dtb -o pcie-gen1.dtbo overlay/pcie-gen1.dts
sudo mkdir -p /boot/overlay-user
sudo cp pcie-gen1.dtbo /boot/overlay-user/
echo "user_overlays=pcie-gen1" | sudo tee -a /boot/orangepiEnv.txt
```

Reboot, and:

```
sunxi:pcie-rc-6000000.pcie:[INFO]: pcie link up success
01:00.0 Serial Attached SCSI controller: Broadcom / LSI SAS3008 [1000:0097]
```

Yes, Gen1 x1 is ~250MB/s of bus for five spinning drives. For a backup box
that's fine. I'll take working over fast.

## Problem 2: no driver in the kernel

The vendor kernel ships without `CONFIG_SCSI_MPT3SAS`. Also without
`CONFIG_SCSI_SAS_ATTRS`, `CONFIG_RAID_ATTRS`, and — this one hurts —
`CONFIG_IRQ_POLL`, which `mpt3sas` links against.

The image does include the matching kernel source at
`/usr/src/orange-pi-5.15-sun60iw2` with a prepared build tree (no
`Module.symvers`, so the dkms.conf passes `KBUILD_MODPOST_WARN=1` and
symbols resolve at load time). `mpt3sas`, `scsi_transport_sas`, and
`raid_class` all build fine as out-of-tree modules.

`irq_poll` doesn't. It's a bool config compiled into the kernel proper, and
its implementation registers a softirq via `open_softirq()`, which isn't an
exported symbol. You cannot just build `lib/irq_poll.c` as a module. This
repo ships a small shim (`dkms/mpt3sas-sunxi-1.0/irq_poll.c`) that provides
the same five-function API on top of tasklets, which also run in softirq
context and use only exported symbols. One wrinkle: `struct irq_poll` is
embedded in driver structs so you can't extend it, and the API has no
destructor; the shim stashes the per-instance tasklet pointer in the unused
`list.next` member and lets it leak (one small allocation per HBA, once).
`mpt3sas` can't tell the difference.

### Assembling and installing the DKMS package

```
sudo cp -r dkms/mpt3sas-sunxi-1.0 /usr/src/

# pull the driver sources out of the vendor kernel tree on the board
K=/usr/src/orange-pi-5.15-sun60iw2
S=/usr/src/mpt3sas-sunxi-1.0
sudo cp $K/drivers/scsi/raid_class.c $K/drivers/scsi/scsi_transport_sas.c \
        $K/drivers/scsi/scsi_sas_internal.h $S/
sudo cp $K/drivers/scsi/mpt3sas/*.c $K/drivers/scsi/mpt3sas/*.h $S/mpt3sas/
sudo cp -r $K/drivers/scsi/mpt3sas/mpi $S/mpt3sas/
sudo cp $K/drivers/hwmon/hwmon.c $S/       # for the hwmon temperature sensor
# (keep the repo's Makefiles — don't overwrite them with the kernel's)

# apply the MSI patch (see Problem 3)
cd $S && sudo patch -p3 mpt3sas/mpt3sas_base.c < /path/to/patches/mpt3sas-msi-fallback.patch

sudo dkms install mpt3sas-sunxi/1.0
sudo modprobe mpt3sas
```

One trap if you also build MD/DM modules (the `md-crypt-sunxi` package —
this kernel is missing software RAID and dm-crypt too): keep the kernel
tree's `.config` pristine. If you enable MD/DM options in it,
`olddefconfig` pulls in `CONFIG_BLOCK_HOLDER_DEPRECATED` via `select`, your
modules then reference `bd_link_disk_holder`, and the running kernel
doesn't export it. Build against the pristine config and the headers give
you inline no-op stubs instead (that's why the dkms.conf passes CONFIG_*
switches on the make command line rather than relying on `.config`).
Cosmetic cost: `/sys/block/md0/slaves` stays empty. The
`md-Makefile-dm-builtin.patch` in this repo is the other piece of that
package: `dm_kobject_release` lives in `dm-builtin.c` behind a
builtin-only config, so it has to be folded into `dm-mod` explicitly.

## Problem 3: driver loads, finds the HBA, then hangs

With the link up and `mpt3sas` loaded, I got further but not all the way:

```
mpt3sas_cm0: MSI-X vectors supported: 96
mpt3sas_cm0: pci_alloc_irq_vectors failed (r=-22) !!!
mpt3sas0: IO-APIC enabled: IRQ 554
...
mpt3sas_cm0: sending port enable !!
mpt3sas_cm0: host_add: handle(0x0001), sas_addr(...), phys(8)
mpt3sas_cm0: _config_request: command timeout
mpt3sas_cm0: sending diag reset !!
mpt3sas_cm0: port enable: aborted due to diag reset
```

The drives were physically fine — all five phys had negotiated 6Gbit — but
discovery died on a command timeout. `/proc/interrupts` showed the fallback
legacy interrupt had fired 81 times and then stopped. The sunxi PCIe driver
models INTx as *edge*-triggered; miss one edge and the driver waits forever
on a completion that already happened. That's the timeout.

Why was it on legacy INTx at all? Two stacked issues:

1. The sunxi host driver implements an MSI controller but not MSI-X (its
   `msi_domain_info` lacks `MSI_FLAG_PCI_MSIX`). The SAS3008 wants MSI-X
   first, so that attempt fails legitimately.
2. `mpt3sas` should then fall back to plain MSI — the flags it passes
   (`PCI_IRQ_ALL_TYPES` when affinity is enabled) include it — but it calls
   `pci_alloc_irq_vectors_affinity()` with
   `min_vecs = ioc->high_iops_queues`, which is 0 on this hardware. The
   kernel's `pci_msi_supported()` rejects any request with nvec < 1, so the
   MSI attempt dies on a sanity check before touching hardware, and the
   internal legacy fallback is skipped too (it requires `min_vecs == 1`).
   Hence `-EINVAL` out of the whole thing. On x86 nobody ever sees this
   because MSI-X succeeds first.

The card advertises plain MSI (`Count=1/1`) and the host supports it.
`patches/mpt3sas-msi-fallback.patch` is the whole fix — two functional
lines in `_base_alloc_irq_vectors()`:

```c
-	int i, irq_flags = PCI_IRQ_MSIX;
+	int i, irq_flags = PCI_IRQ_MSIX | PCI_IRQ_MSI;
...
 	i = pci_alloc_irq_vectors_affinity(ioc->pdev,
-	    ioc->high_iops_queues,
+	    max(ioc->high_iops_queues, 1),
 	    nr_msix_vectors, irq_flags, descp);
```

Rebuild, reload:

```
mpt3sas0-msix0: PCI-MSI-X enabled: IRQ 555
mpt3sas_cm0: port enable: SUCCESS
scsi 0:0:0:0: Direct-Access     HGST     HUS724040ALS640
```

(The "MSI-X" in that log line is just the driver's label; it's a single
plain MSI vector.) All five drives appeared and have been solid since —
one MSI vector and a single reply queue is nothing for five spinning disks.

## Bonus: reading the HBA temperature

The SAS3008 runs hot and is designed for server airflow, so once it worked I
wanted to watch its temperature. The IOC reports it in MPI IO Unit Page 7,
which is what storcli reads — but Broadcom doesn't ship arm64 tools, and this
kernel doesn't expose it anywhere.

Two options in this repo:

**Userspace, no kernel changes:** `tools/mpt3sas-ioc-temp.c` sends the
config-page request through the `/dev/mpt3ctl` passthrough, same mechanism
storcli uses. One firmware quirk: this SAS3008 rejects the usual two-step
header-then-read sequence through the passthrough (`IOCStatus 0x0003`,
invalid SGL, on the zero-length step), so the tool does a direct
READ_CURRENT with a supplied length. Also note the ioctl number encodes
`sizeof(struct mpt3_ioctl_command)`, so the struct must keep its `mf[1]`
flexible tail — size the buffer separately or the ioctl returns ENOTTY.

```
gcc -O2 -o hba-temp tools/mpt3sas-ioc-temp.c
sudo ./hba-temp
SAS3008 IOC temperature: 47 C
```

**Proper hwmon integration:** `patches/mpt3sas-ioc-temp-hwmon.patch` adds an
IO Unit Page 7 getter to `mpt3sas_config.c` and registers a hwmon sensor at
probe, so `sensors` and anything hwmon-aware just sees it. One more vendor
kernel surprise here: `CONFIG_HWMON` isn't set either — there is no hwmon
subsystem at all on this image, which is why `sensors` shows nothing even
for the SoC. hwmon is tristate, so the DKMS package builds
`drivers/hwmon/hwmon.c` as a module too (copy it in next to the other
sources) and `mpt3sas.ko` picks it up as a dependency. If you take this
route, note the `KCFLAGS` defines in the dkms.conf: without
`CONFIG_SCSI_SAS_ATTRS_MODULE` defined at compile time, the scsi headers
emit inline no-op stubs of the rphy helpers and things break in confusing
ways.

## Summary of gotchas

- "PCIe speed of Gen1" from the sunxi driver does not mean the link is up.
  Trust `lspci`'s `DLActive` bit and the presence/absence of
  `pcie link up success`, not the speed print.
- If a device won't enumerate on the Orange Pi 4 Pro / A733, try
  `max-link-speed = <1>` before anything else. Overlay method above, easy
  to revert, no DTB surgery.
- A rescan or driver rebind failing identically is strong evidence against
  "endpoint wasn't ready in time" theories. Cheap test, do it early.
- The vendor kernel is missing more than you think. Check
  `/boot/config-$(uname -r)` for everything your workload needs before
  assuming a driver problem is a hardware problem.
- Legacy INTx on this platform is not reliable under sustained load.
  Anything that can use MSI, should. If a driver mysteriously stalls with
  `IO-APIC enabled` in its log, check whether MSI allocation failed first.
- `mpt3sas` never tries plain MSI on hosts without MSI-X support, due to
  the `min_vecs = 0` interaction above. I suspect this bites other ARM
  boards with DesignWare-based PCIe and MSI-only irq domains.
- If you update the kernel package, make sure the matching source tree
  lands in `/usr/src` before rebooting, or DKMS has nothing to build
  against and you lose the HBA (and everything behind it). I keep the
  kernel packages on `apt-mark hold` and update deliberately.

## License

The kernel-derived pieces (patches, Makefile fragments, and the irq_poll
shim, which reimplements a GPL-2.0 kernel API) are GPL-2.0, same as the
kernel. See LICENSE.
