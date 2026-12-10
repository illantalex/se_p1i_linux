#!/bin/sh
# payload.sh HANDOVER_DIR -- the bare-metal payload p1i_linux.bin: the handover project's
# stub (baremetal/handover_stub.S) followed by build/zImage-p1i, written to
# HANDOVER_DIR/baremetal/ (the same as "./build-linux.sh payload" there, without wine).
set -e
H=${1:?usage: payload.sh HANDOVER_DIR}
Z=$(pwd)/build/zImage-p1i
[ -f "$Z" ] || { echo "$Z missing: build the kernel first" >&2; exit 1; }
cd "$H/baremetal"
arm-none-eabi-as -mcpu=arm926ej-s -o handover_stub.o handover_stub.S
arm-none-eabi-ld -T linker.ld -nostdlib -o handover_stub.elf handover_stub.o
arm-none-eabi-objcopy -O binary handover_stub.elf handover_stub.bin
cp "$Z" zImage-p1i
cat handover_stub.bin zImage-p1i > p1i_linux.bin
size=$(stat -c %s p1i_linux.bin)
[ "$size" -le 4194304 ] || { echo "p1i_linux.bin is $size bytes: over the handover's 4 MB" >&2; exit 1; }
echo "$H/baremetal/p1i_linux.bin: $size bytes, md5 $(md5sum < p1i_linux.bin | cut -d' ' -f1)"
