#!/bin/bash
# Private copy of the GPU verification guest, with an independent QMP and BAR.
set -euo pipefail
project=$(cd "$(dirname "$0")/../.." && pwd)
scripts="$project/scripts/bench-desktop-return"
base="$project/vm/windows-test"
orig="$base/gpu-verify"
runtime="$project/temp/ivshmem-0nmpAepN/runtime"
transport="$project/temp/transport-z2AOhzWa"
state=${1:?specify new private directory below vm/windows-test}
state=$(realpath -m "$state")
[[ "$state" == "$base/"* && ! -e "$state" ]]
umask 077
mkdir -m 700 "$state"
python3 "$scripts/backup.py" "$orig/control.sock" "$orig/windows.qcow2" "$state/base.qcow2" >"$state/backup.log"
qemu-img create -f qcow2 -F qcow2 -b "$state/base.qcow2" "$state/overlay.qcow2"
# Keep an initial copy as well. Other isolated tests may use the same read-only
# standalone disk with their own copies of the firmware and TPM state.
cp "$orig/uefi-vars.fd" "$state/source-vars.fd"
cp "$orig/tpm/tpm2-00.permall" "$state/source-tpm2.permall"
firmware="$project/temp/desktop-meter/firmware"
if command -v virt-fw-vars >/dev/null; then
  var_tool=$(command -v virt-fw-vars)
else
  var_tool="$firmware/bin/virt-fw-vars"
  export PYTHONPATH="$firmware${PYTHONPATH:+:$PYTHONPATH}"
fi
"$var_tool" -i "$state/source-vars.fd" --set-json "$scripts/gop-1080.json" -o "$state/uefi-vars.fd" >"$state/gop.log" 2>&1
mkdir "$state/tpm"
cp "$state/source-tpm2.permall" "$state/tpm/tpm2-00.permall"
broker=$(mktemp -d "$project/temp/windows-test/dmXXXXXX")
echo "$broker" >"$state/broker-path"
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/nvidia_icd.json
nohup python3 -u "$transport/exportlab/broker.py" "$broker" >"$state/broker.log" 2>&1 </dev/null & echo $! >"$state/broker.pid"
for _ in {1..80}; do [[ ! -S "$broker/qemu.sock" ]] || break; sleep .1; done
test -S "$broker/qemu.sock"
# The guest and server authenticate with the first 24 bytes in this file.
head -c 24 "$(cat "$project/temp/ivshmem-0nmpAepN/shm-path")" >"$state/primary.bar"
truncate -s 32M "$state/primary.bar"
swtpm socket --tpm2 --tpmstate dir="$state/tpm" --ctrl type=unixio,path="$state/tpm.sock" --terminate --daemon
nohup "$runtime" qemu-system-x86_64 -name EVQ-Desktop-Measurement -machine q35,accel=kvm -cpu host -smp 4 -m 8192 -rtc base=localtime \
 -drive if=pflash,unit=0,format=raw,readonly=on,file="$base/uefi-code.fd" -drive if=pflash,unit=1,format=raw,file="$state/uefi-vars.fd" -global driver=cfi.pflash01,property=secure,value=on \
 -chardev socket,id=tpm,path="$state/tpm.sock" -tpmdev emulator,id=vtpm,chardev=tpm -device tpm-crb,tpmdev=vtpm \
 -object memory-backend-file,id=ivm,size=32M,share=on,mem-path="$state/primary.bar" -device ivshmem-plain,memdev=ivm \
 -chardev socket,id=vkdirect,path="$broker/qemu.sock" -device ivshmem-doorbell,id=vkbar,chardev=vkdirect,vectors=1 \
 -drive if=ide,format=qcow2,file="$state/overlay.qcow2" -drive if=ide,media=cdrom,readonly=on,format=raw,file="$orig/gpu-tools.iso" \
 -device qemu-xhci -device usb-tablet -nic user,model=e1000,mac=52:54:00:32:64:84 -vga std -global VGA.xres=1920 -global VGA.yres=1080 -vnc 127.0.0.1:64,to=85 \
 -qmp unix:"$state/control.sock",server=on,wait=off -pidfile "$state/qemu.pid" -serial file:"$state/serial.log" >"$state/qemu.log" 2>&1 </dev/null &
for _ in {1..50}; do [[ ! -S "$state/control.sock" ]] || break; sleep .2; done
test -S "$state/control.sock" || { cat "$state/qemu.log"; exit 1; }
python3 "$scripts/qmp_client.py" "$state/control.sock" query-status
