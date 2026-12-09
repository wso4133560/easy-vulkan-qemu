# QEMU/KVM Vulkan DMA_BUF broker

The Linux broker exposes an 8 MiB Vulkan allocation through a second virtual PCI device. QEMU and the renderer receive file descriptors referring to the same allocation. The broker selects a compatible host-visible, coherent, cached system-memory type from one Vulkan physical device. The Windows ICD recognizes the header and the renderer checks the physical device UUID and memory type.

## Build and launch

Requirements include Linux, a Vulkan 1.1 development environment with external-memory-fd and DMA_BUF support, Python 3.10+, QEMU with ivshmem-doorbell and an accessible KVM device. Commands below use the tested NVIDIA ICD path. Run from the directory containing this file.

```sh
make
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/nvidia_icd.json
export VK_DRIVER_FILES="$VK_ICD_FILENAMES"
run=$(mktemp -d /tmp/evq-direct-XXXXXXXX)
python3 broker.py "$run" >"$run/broker.log" 2>&1 &
broker_pid=$!
while [ ! -S "$run/qemu.sock" ]; do
    kill -0 "$broker_pid" || { cat "$run/broker.log"; exit 1; }
    sleep 0.1
done
export VK_REMOTING_DIRECT_SOCKET="$run/renderer.sock"
```

Start the patched renderer with this environment. Add both arguments below to the VM's existing QEMU command alongside its original control ivshmem PCI device. Windows needs the ivshmem driver on the second PCI function. Each VM uses a fresh private broker directory and allocation. The broker exits on QEMU disconnect or SIGTERM.

```sh
-chardev "socket,id=vkdirect,path=$run/qemu.sock" \
-device ivshmem-doorbell,id=vkbar,chardev=vkdirect,vectors=1
```

## Verify the host path

`make check` builds a small x86 Multiboot payload and boots it in an ephemeral, diskless QEMU q35/KVM VM. The test records the guest reading the exported header and writing a marker at BAR2+4 MiB. A second host process imports the DMA_BUF on the same Vulkan physical device, executes a Vulkan transfer of that marker to the next word, and waits for its queue. The vCPU reads the GPU-written word from the BAR and acknowledges it in a third word. The Windows shared transport verification archive includes qemu-import.log from an RTX 3080 with QEMU 6.2. The smoke test sets both NVIDIA ICD path variables.

## Broker interface

The renderer connects to `renderer.sock` using UNIX SOCK_SEQPACKET. The reply contains a single SCM_RIGHTS descriptor and a 48-byte little-endian packet. Offsets 0, 8, 24, 40 and 44 hold magic `EVQDMAB1`, a 16-byte VM cookie, 16-byte Vulkan device UUID, 32-bit memory type and 32-bit allocation size. Keep the connection open for the renderer lease. A concurrent renderer receives EOF. Closing the connection releases the lease. Trusted same-user processes share the host socket directory.

The allocation header contains the same magic and cookie at offsets 0 and 8. Updated peers reserve the first 65,536 bytes for the header and negotiate the remaining bytes through 8,388,608 for suballocation. Legacy peers retain the interval from byte 4,194,304 through 8,388,608. `qemu.sock` uses ivshmem v0 with one interrupt vector. The memory-sharing path exports and imports the DMA_BUF itself. QEMU 6.2's memory-backend-file did not open /dev/fdset/97 in these tests.
