#!/bin/sh
# platform: macOS-only -- drives 10.9 kext, QEMU, or bare-metal test host
# spec: HYPERVISOR.md -- devvm.sh image | up | ip | ssh [CMD...] | snap NAME | revert NAME | down | destroy
#   The Mavericks guest that the HVF kext is developed in: VMware Fusion on a 10.9 host, nested VT-x on
#   (vhv.enable), 2 vCPUs, gdb stub and a serial log. No GUI install: `image` runs Apple's installer from
#   InstallESD.dmg onto a disk image on the host (needs sudo), adds a first-boot script that makes the
#   vagrant user and turns on sshd, and converts the result to a VMDK.
#   MEDIA  InstallESD.dmg, e.g. from: longboat media fetch 10.9 --into DIR
#   VMDIR  where the VM lives (local disk; about 12 GB)
#   WORK   scratch for the intermediate sparse image (about 10 GB; may be NFS)
set -e
MEDIA=${MEDIA:-$HOME/Documents/code/vm-media/mavericks-10.9/InstallESD.dmg}
VMDIR=${VMDIR:-$HOME/vm-scratch/hvfdev.vmwarevm}
WORK=${WORK:-$(dirname "$MEDIA")/work}
VMX=$VMDIR/hvfdev.vmx
KEY=$VMDIR/id_rsa
VR="/Applications/VMware Fusion.app/Contents/Library/vmrun"
VNCPORT=${VNCPORT:-5979}
GUSER=vagrant

mac() { sed -n 's/^ethernet0.generatedAddress = "\(.*\)"/\1/p' "$VMX"; }
ip() {
  m=$(mac); [ -n "$m" ] || { echo "no MAC yet; has the VM booted?" >&2; return 1; }
  # spec: HYPERVISOR.md -- Last lease for our MAC in Fusion's NAT DHCP server.
  awk -v m="$m" '/^lease /{a=$2} /hardware ethernet/{h=$3; sub(";","",h); if (tolower(h)==tolower(m)) last=a} END{if(last)print last; else exit 1}' \
    /var/db/vmware/vmnet-dhcpd-vmnet8.leases
}
sshq() {
  ssh -i "$KEY" -o IdentitiesOnly=yes -o UserKnownHostsFile="$VMDIR/known_hosts" -o StrictHostKeyChecking=no \
    -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa -o Ciphers=aes128-ctr,aes256-ctr \
    -o WarnWeakCrypto=no -o BatchMode=yes -o ConnectTimeout=10 "$GUSER@$(ip)" "$@"
}

case ${1:-} in
image)
  [ -f "$MEDIA" ] || { echo "no media at $MEDIA" >&2; exit 1; }
  [ ! -e "$VMDIR/disk.vmdk" ] || { echo "$VMDIR/disk.vmdk exists" >&2; exit 1; }
  mkdir -p "$VMDIR" "$WORK"
  [ -f "$KEY" ] || ssh-keygen -q -t rsa -b 3072 -N '' -C hvfdev -f "$KEY"
  # spec: HYPERVISOR.md -- Mount points must be on a local disk: mounting HFS on an NFS directory fails ("no mountable file systems").
  MNT=$(mktemp -d /tmp/hvfdev.XXXXXX); ESD=$MNT/esd; TGT=$MNT/target; IMG=$WORK/hvfdev.sparseimage
  cleanup() { hdiutil detach "$TGT" -force >/dev/null 2>&1 || true; hdiutil detach "$ESD" -force >/dev/null 2>&1 || true; }
  trap cleanup EXIT
  rm -f "$IMG"; mkdir -p "$ESD" "$TGT"
  hdiutil attach "$MEDIA" -mountpoint "$ESD" -nobrowse -noverify -readonly
  hdiutil create -size 40g -type SPARSE -fs HFS+J -volname "Macintosh HD" -layout GPTSPUD "$IMG"
  sudo hdiutil attach "$IMG" -mountpoint "$TGT" -nobrowse -noverify -owners on
  sudo installer -verboseR -pkg "$ESD/Packages/OSInstall.mpkg" -target "$TGT"

  # spec: HYPERVISOR.md -- Skip Setup Assistant; make the user and enable sshd on first boot.
  sudo touch "$TGT/private/var/db/.AppleSetupDone"
  sudo mkdir -p "$TGT/usr/local/hvfdev"
  sudo tee "$TGT/usr/local/hvfdev/firstboot.sh" >/dev/null <<EOF
#!/bin/sh
exec >>/var/log/hvfdev-firstboot.log 2>&1
set -x
until dscl . -list /Users >/dev/null 2>&1; do sleep 2; done
if ! dscl . -read /Users/$GUSER >/dev/null 2>&1; then
  dscl . -create /Users/$GUSER
  dscl . -create /Users/$GUSER UserShell /bin/bash
  dscl . -create /Users/$GUSER RealName "$GUSER"
  dscl . -create /Users/$GUSER UniqueID 501
  dscl . -create /Users/$GUSER PrimaryGroupID 20
  dscl . -create /Users/$GUSER NFSHomeDirectory /Users/$GUSER
  dscl . -passwd /Users/$GUSER $GUSER
  dscl . -append /Groups/admin GroupMembership $GUSER
  createhomedir -c -u $GUSER
fi
mkdir -p /Users/$GUSER/.ssh
echo '$(cat "$KEY.pub")' > /Users/$GUSER/.ssh/authorized_keys
chmod 700 /Users/$GUSER/.ssh; chmod 600 /Users/$GUSER/.ssh/authorized_keys
chown -R $GUSER:staff /Users/$GUSER/.ssh
grep -q '^$GUSER ' /etc/sudoers || echo '$GUSER ALL=(ALL) NOPASSWD: ALL' >> /etc/sudoers
scutil --set ComputerName hvfdev; scutil --set LocalHostName hvfdev
systemsetup -setremotelogin on || launchctl load -w /System/Library/LaunchDaemons/ssh.plist
pmset -a sleep 0 displaysleep 0 disksleep 0
softwareupdate --schedule off
# The login window's screen saver draws in software and takes most of a CPU.
defaults write /Library/Preferences/com.apple.screensaver loginWindowIdleTime 0
rm -f /Library/LaunchDaemons/dev.mavergreen.hvfdev.firstboot.plist
EOF
  sudo chmod 755 "$TGT/usr/local/hvfdev/firstboot.sh"
  sudo tee "$TGT/Library/LaunchDaemons/dev.mavergreen.hvfdev.firstboot.plist" >/dev/null <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>dev.mavergreen.hvfdev.firstboot</string>
  <key>ProgramArguments</key><array><string>/usr/local/hvfdev/firstboot.sh</string></array>
  <key>RunAtLoad</key><true/>
</dict>
</plist>
EOF
  sudo chown root:wheel "$TGT/Library/LaunchDaemons/dev.mavergreen.hvfdev.firstboot.plist"
  sudo chmod 644 "$TGT/Library/LaunchDaemons/dev.mavergreen.hvfdev.firstboot.plist"
  sudo bless --folder "$TGT/System/Library/CoreServices" --bootefi
  sudo hdiutil detach "$TGT"; hdiutil detach "$ESD"; trap - EXIT

  dev=$(sudo hdiutil attach "$IMG" -nomount -noverify | awk 'NR==1{print $1}')
  sudo qemu-img convert -f raw -O vmdk -o adapter_type=lsilogic,subformat=monolithicSparse "/dev/r${dev#/dev/}" "$VMDIR/disk.vmdk"
  sudo hdiutil detach "$dev"
  sudo chown "$(id -un):$(id -gn)" "$VMDIR/disk.vmdk"
  rm -f "$IMG"
  cat > "$VMX" <<EOF
.encoding = "UTF-8"
config.version = "8"
virtualHW.version = "12"
displayName = "hvfdev (Mavericks, nested VT-x, HVF kext development)"
guestOS = "darwin13-64"
firmware = "efi"
memsize = "4096"
numvcpus = "2"
vhv.enable = "TRUE"
smc.present = "TRUE"
hpet0.present = "TRUE"
ich7m.present = "TRUE"
usb.present = "TRUE"
keyboard.vusb.enable = "TRUE"
mouse.vusb.enable = "TRUE"
sata0.present = "TRUE"
sata0:0.present = "TRUE"
sata0:0.fileName = "disk.vmdk"
ethernet0.present = "TRUE"
ethernet0.connectionType = "nat"
ethernet0.virtualDev = "e1000"
ethernet0.addressType = "generated"
serial0.present = "TRUE"
serial0.fileType = "file"
serial0.fileName = "serial.log"
debugStub.listen.guest64 = "TRUE"
RemoteDisplay.vnc.enabled = "TRUE"
RemoteDisplay.vnc.port = "$VNCPORT"
mainMem.useNamedFile = "FALSE"
isolation.tools.hgfs.disable = "TRUE"
tools.syncTime = "FALSE"
msg.autoAnswer = "TRUE"
EOF
  echo "built $VMDIR" ;;
up)      "$VR" -T fusion start "$VMX" nogui ;;
ip)      ip ;;
ssh)     shift; sshq "$@" ;;
snap)    "$VR" -T fusion snapshot "$VMX" "$2" ;;
revert)  "$VR" -T fusion revertToSnapshot "$VMX" "$2" && "$VR" -T fusion start "$VMX" nogui ;;
down)    sshq sudo shutdown -h now || "$VR" -T fusion stop "$VMX" hard ;;
destroy) "$VR" -T fusion stop "$VMX" hard 2>/dev/null || true; "$VR" -T fusion deleteVM "$VMX" ;;
*) echo "usage: devvm.sh image|up|ip|ssh [CMD...]|snap NAME|revert NAME|down|destroy" >&2; exit 2 ;;
esac
