# Hypervisor for Mavericks

`Hypervisor.framework` for Mac OS X 10.9 Mavericks.

Apple's HVF first appeared in 10.10 Yosemite. This is not a backport, but rather a from-scratch API workalike.

## How to use

The kernel extension loads automatically at boot (`IOResources` matching) and does not require `sudo`. It supports up to 16 vCPUs per VM and up to 64 simultaneous VMs (one per process).

### Bare-metal opt-in

On a real Mac (outside a VM), the kext refuses to load until you opt that machine in:

```sh
sudo sh -c 'sysctl -n hw.model > /etc/hvf-metal-ok'
```

Then reboot (or run `sudo kextload /Library/Extensions/hypervisor.kext`).

Tested bare-metal models:

- `MacBookPro10,1` (Ivy Bridge, OS X 10.9.5)

Please file an issue if your Mac isn't listed and works well, or is listed and doesn't.

You need a `qemu` linked with `Hypervisor.framework`, currently left as an exercise for the reader.

Some examples of accelerated guests:

### Alpine Linux

```sh
curl -O https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/alpine-virt-3.25.1-x86_64.iso
qemu-system-x86_64 \
    -accel hvf -machine pc -cpu host -m 512 -smp 2 \
    -display none -serial mon:stdio \
    -cdrom alpine-virt-3.25.1-x86_64.iso -boot d \
    -netdev user -device virtio-net-pci
```

### NetBSD

```sh
curl -O https://cdn.netbsd.org/pub/NetBSD/images/11.1/NetBSD-11.1-amd64-live.img.gz
gunzip NetBSD-11.1-amd64-live.img.gz
qemu-system-x86_64 \
    -accel hvf -machine pc -cpu host -m 2048 -smp 2 \
    -display none -serial mon:stdio \
    -drive file=NetBSD-11.1-amd64-live.img,if=virtio,format=raw \
    -netdev user -device virtio-net-pci
```

When NetBSD's boot loader comes up:

1. Press `3`
2. Enter `consdev com0`
3. Enter `boot`

## Limitations

Compared to 10.10's Hypervisor.framework, and to VMware Fusion 8:

- Up to 16 vCPUs per VM and 64 simultaneous VMs (one per process), subject to a host-wide wired-RAM cap
- No `vmnet.framework`, only QEMU's user-mode networking
- NetBSD chooses emulated `hpet0`, which loses time across sleep and load
- Standby and hibernation have not been tested
- No GUI

These are being worked on.
