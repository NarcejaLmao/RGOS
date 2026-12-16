#!/usr/bin/env bash
# Experimental MiniLoong Pocket 1 RK3566 SD image assembler.
# Requires root for loop devices and filesystem creation.
set -Eeuo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEVICE_DIR="$ROOT/devices/miniloong-pocket-1"
PAYLOAD="${1:?usage: assemble_miniloong_image.sh ROOTFS_PAYLOAD OUTPUT_DIR}"
OUTDIR="${2:?usage: assemble_miniloong_image.sh ROOTFS_PAYLOAD OUTPUT_DIR}"
IMAGE="$OUTDIR/RGOS-miniloong-pocket-1.img"
BOOT_MIB=768
RESOURCE_MIB=16
ROOTFS_MIB=1024
IMAGE_MIB=3072
ALIGN_SECTORS=2048
SECTOR=512
mkdir -p "$OUTDIR"
for f in "$DEVICE_DIR/linux" "$DEVICE_DIR/rk3566-miniloong.dtb" "$DEVICE_DIR/uboot.img" "$DEVICE_DIR/resource.img" "$PAYLOAD"; do
  [[ -s "$f" ]] || { echo "Missing required image input: $f" >&2; exit 1; }
done
[[ $(stat -c %s "$PAYLOAD") -le $((ROOTFS_MIB*1024*1024)) ]] || { echo "RGOS rootfs exceeds ${ROOTFS_MIB} MiB partition" >&2; exit 1; }
[[ $(stat -c %s "$DEVICE_DIR/uboot.img") -le $((4*1024*1024)) ]] || { echo "U-Boot FIT exceeds reserved 4 MiB region" >&2; exit 1; }
command -v sfdisk >/dev/null; command -v losetup >/dev/null; command -v mkfs.vfat >/dev/null; command -v mkfs.exfat >/dev/null
command -v sudo >/dev/null
rm -f "$IMAGE" "$IMAGE.gz"
truncate -s "${IMAGE_MIB}M" "$IMAGE"
# Partition 1 begins at 16 MiB. Partition 2 is a raw resource area. RGOS is a
# filesystem image (squashfs/ext4) written directly to partition 3.
BOOT_START=$((16*1024*1024/SECTOR))
BOOT_SECTORS=$((BOOT_MIB*1024*1024/SECTOR))
RES_START=$((BOOT_START+BOOT_SECTORS))
RES_SECTORS=$((RESOURCE_MIB*1024*1024/SECTOR))
ROOT_START=$((RES_START+RES_SECTORS))
ROOT_SECTORS=$((ROOTFS_MIB*1024*1024/SECTOR))
SHARE_START=$((ROOT_START+ROOT_SECTORS))
SHARE_SECTORS=$((IMAGE_MIB*1024*1024/SECTOR-SHARE_START-ALIGN_SECTORS))
cat > "$OUTDIR/miniloong.sfdisk" <<PARTS
label: gpt
unit: sectors

start=$BOOT_START, size=$BOOT_SECTORS, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="BOOT"
start=$RES_START, size=$RES_SECTORS, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="RESOURCE"
start=$ROOT_START, size=$ROOT_SECTORS, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="RGOS"
start=$SHARE_START, size=$SHARE_SECTORS, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="SHARE"
PARTS
# Keep partition types as canonical GPT type GUIDs. util-linux sfdisk versions
# differ in their handling of short aliases such as 8300/0700 in script mode.
# Validate the calculated geometry before asking sfdisk to commit the table.
(( BOOT_START >= 34 )) || { echo "BOOT overlaps GPT metadata" >&2; exit 1; }
(( RES_START == BOOT_START + BOOT_SECTORS )) || { echo "RESOURCE start is not contiguous" >&2; exit 1; }
(( ROOT_START == RES_START + RES_SECTORS )) || { echo "RGOS start is not contiguous" >&2; exit 1; }
(( SHARE_START == ROOT_START + ROOT_SECTORS )) || { echo "SHARE start is not contiguous" >&2; exit 1; }
(( SHARE_SECTORS > 0 )) || { echo "SHARE partition has no space" >&2; exit 1; }
echo "Writing MiniLoong GPT partition table:"
cat "$OUTDIR/miniloong.sfdisk"
sfdisk --no-reread "$IMAGE" < "$OUTDIR/miniloong.sfdisk"
# The supplied bundle contains a 4 MiB RK3566 FIT U-Boot, but no idbloader.img.
# The common 8 MiB FIT placement is experimental and does not prove BootROM startup.
dd if="$DEVICE_DIR/uboot.img" of="$IMAGE" bs=512 seek=16384 conv=notrunc,fsync status=none
LOOP="$(sudo losetup --find --show --partscan "$IMAGE")"
BOOT_MNT="$(mktemp -d)"; SHARE_MNT="$(mktemp -d)"
cleanup() { sudo umount "$BOOT_MNT" 2>/dev/null || true; sudo umount "$SHARE_MNT" 2>/dev/null || true; sudo losetup -d "$LOOP" 2>/dev/null || true; rmdir "$BOOT_MNT" "$SHARE_MNT" 2>/dev/null || true; }
trap cleanup EXIT
for _ in $(seq 1 20); do [[ -b "${LOOP}p4" ]] && break; sleep 0.25; done
for p in 1 2 3 4; do [[ -b "${LOOP}p$p" ]] || { echo "Missing loop partition ${LOOP}p$p" >&2; exit 1; }; done
sudo mkfs.vfat -F 32 -n BOOT "${LOOP}p1"
sudo dd if="$DEVICE_DIR/resource.img" of="${LOOP}p2" bs=1M conv=notrunc,fsync status=none
sudo dd if="$PAYLOAD" of="${LOOP}p3" bs=4M conv=notrunc,fsync status=none
sudo mkfs.exfat -n SHARE "${LOOP}p4"
sudo mount "${LOOP}p1" "$BOOT_MNT"
sudo mkdir -p "$BOOT_MNT/boot" "$BOOT_MNT/fdts" "$BOOT_MNT/extlinux"
sudo install -m 0644 "$DEVICE_DIR/linux" "$BOOT_MNT/boot/linux"
sudo install -m 0644 "$DEVICE_DIR/rk3566-miniloong.dtb" "$BOOT_MNT/fdts/rk3566-miniloong.dtb"
sudo install -m 0644 "$DEVICE_DIR/rk3566-miniloong-fdts.dtb" "$BOOT_MNT/fdts/rk3566-miniloong-fdts.dtb"
sudo install -m 0644 "$DEVICE_DIR/initrd.lz4" "$BOOT_MNT/boot/knulli-initrd.lz4"
sudo install -m 0644 "$DEVICE_DIR/knulli-boot.conf" "$BOOT_MNT/knulli-boot.conf"
sudo install -m 0644 "$DEVICE_DIR/knulli.board" "$BOOT_MNT/knulli.board"
sudo install -m 0644 "$DEVICE_DIR/hwrev.ini.example" "$BOOT_MNT/hwrev.ini.example"
sudo install -m 0644 "$DEVICE_DIR/cores.manifest" "$BOOT_MNT/cores.manifest"
sudo install -m 0644 "$DEVICE_DIR/boot-env/boot.env.txt" "$BOOT_MNT/boot.env.txt"
# RD_FILE is gzip-compressed newc cpio; the kernel identifies compression by magic,
# not by the filename extension used by this KNULLI extlinux config.
sudo install -m 0644 "$ROOT/work/ramdisk.cpio.gz" "$BOOT_MNT/boot/initrd.lz4"
sudo install -m 0644 "$DEVICE_DIR/hwrev.ini" "$BOOT_MNT/hwrev.ini"
sudo install -m 0644 "$DEVICE_DIR/knulli-boot.conf" "$BOOT_MNT/knulli-boot.conf"
sudo tee "$BOOT_MNT/extlinux/extlinux.conf" >/dev/null <<'EXTLINUX'
LABEL rgos
  MENU LABEL RGOS - MiniLoong Pocket 1 (experimental)
  LINUX /boot/linux
  INITRD /boot/initrd.lz4
  FDT /fdts/rk3566-miniloong.dtb
  APPEND rgos.rootpart=RGOS rootwait quiet loglevel=4 console=tty3 console=ttyS2,1500000n8 fbcon=rotate:0 vt.global_cursor_default=0 board=miniloong
EXTLINUX
sync
cleanup
trap - EXIT
# The image is intentionally compressed for GitHub Actions artifacts and SD flashing.
gzip -f -6 "$IMAGE"
(cd "$OUTDIR" && sha256sum RGOS-miniloong-pocket-1.img.gz miniloong.sfdisk > SHA256SUMS)
echo "Created $IMAGE.gz"
echo "WARNING: experimental layout; supplied bundle has no idbloader.img or verified factory GPT. Validate boot chain on recoverable SD hardware before distribution."
