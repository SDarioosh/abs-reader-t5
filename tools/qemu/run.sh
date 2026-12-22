#!/bin/sh
# Emulator run of the firmware in Espressif's QEMU (docs/TESTING.md "Emulator run").
# Runs on the host; every ESP-IDF step runs in the espressif/idf image (it has QEMU too).
#
#   tools/qemu/run.sh build              build the QEMU variant into build-qemu/
#   tools/qemu/run.sh flash SD_DIR       make build-qemu/qemu_flash.bin: bootloader, partition
#                                        table, app and the "sdcard" FAT partition filled from
#                                        SD_DIR (its abs-reader/config.json etc.)
#   tools/qemu/run.sh qemu [PORT]        run it; the console (UART0) listens on tcp PORT
#                                        (default 5555) until a client connects
#
# Env: IDF_IMAGE (default espressif/idf:v5.5.2), DOCKER (default "sudo -n docker" when not
# root and docker needs it). The container uses the host's network, so QEMU's user network
# reaches the host as 10.0.2.2 (the ABS test container's published port).
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
IMAGE=${IDF_IMAGE:-espressif/idf:v5.5.2}
if [ -z "${DOCKER:-}" ]; then
    if docker info >/dev/null 2>&1; then DOCKER=docker; else DOCKER="sudo -n docker"; fi
fi
B=build-qemu
# partitions_qemu.csv: the "sdcard" partition
SD_OFFSET=0xA20000
SD_SIZE=6160384
OTADATA_OFFSET=0xf000

idf() { $DOCKER run --rm --network host -v "$ROOT:/project" -w /project "$@"; }

case "${1:-}" in
build)
    idf "$IMAGE" bash -c "idf.py -B $B -D SDKCONFIG=$B/sdkconfig \
        -D SDKCONFIG_DEFAULTS='sdkconfig.defaults;sdkconfig.qemu' build"
    ;;
flash)
    SD=$(cd "${2:?usage: $0 flash SD_DIR}" && pwd)
    idf -v "$SD:/sd:ro" "$IMAGE" bash -c "set -e
        python \$IDF_PATH/components/fatfs/wl_fatfsgen.py /sd --output_file $B/sdcard.img \
            --partition_size $SD_SIZE --sector_size 4096 --long_name_support
        cd $B && python -m esptool --chip esp32s3 merge_bin --output qemu_flash.bin \
            --fill-flash-size 16MB @flash_args $SD_OFFSET sdcard.img
        # otadata: boot ota_0. On a chip the bootloader writes this on the first start; in
        # this QEMU its flash writes hang (sdkconfig.qemu), so the image carries it.
        python -c \"import binascii, struct
e = struct.pack('<I', 1) + b'\\xff' * 20 + struct.pack('<I', 2)
e += struct.pack('<I', binascii.crc32(struct.pack('<I', 1), 0xFFFFFFFF) & 0xFFFFFFFF)
f = open('qemu_flash.bin', 'r+b'); f.seek($OTADATA_OFFSET); f.write(e)\"
        # eFuses of a chip revision 0.3 ESP32-S3, as idf.py qemu writes them
        python -c \"open('qemu_efuse.bin', 'wb').write(bytes(38) + b'\\x0c' + bytes(1024 - 39))\"
        chown $(id -u):$(id -g) sdcard.img qemu_flash.bin qemu_efuse.bin"
    ;;
qemu)
    PORT=${2:-5555}
    # -m 8M + is_octal: the T5's 8 MB octal PSRAM. The watchdog timers are off (QEMU's
    # timing is not real time).
    idf --name abs-reader-qemu "$IMAGE" bash -c "qemu-system-xtensa -M esp32s3 -m 8M \
        -drive file=$B/qemu_flash.bin,if=mtd,format=raw \
        -drive file=$B/qemu_efuse.bin,if=none,format=raw,id=efuse \
        -global driver=nvram.esp32s3.efuse,property=drive,value=efuse \
        -global driver=timer.esp32s3.timg,property=wdt_disable,value=true \
        -global driver=ssi_psram,property=is_octal,value=true \
        -nic user,model=open_eth -nographic -monitor none \
        -serial tcp::$PORT,server"
    ;;
*)
    echo "usage: $0 build | flash SD_DIR | qemu [PORT]" >&2
    exit 2
    ;;
esac
