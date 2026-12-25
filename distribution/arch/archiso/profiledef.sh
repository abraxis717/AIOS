#!/usr/bin/env bash
# shellcheck disable=SC2034
# The AIOS live image, for mkarchiso. Built by distribution/arch/scripts/live_image.sh,
# which sets AIOS_VERSION and SOURCE_DATE_EPOCH.
iso_name="${AIOS_IMAGE:-aios}"   # aios, aios-core or aios-extended
iso_label="AIOS_$(date -u --date="@${SOURCE_DATE_EPOCH:-0}" +%Y%m%d)"
iso_publisher="AIOS project <https://github.com/abraxis717/AIOS>"
iso_application="AIOS live system, based on Arch Linux"
iso_version="${AIOS_VERSION:?}"
install_dir="aios"
buildmodes=('iso')
bootmodes=('bios.syslinux' 'uefi.systemd-boot')
pacman_conf="pacman.conf"
airootfs_image_type="squashfs"
airootfs_image_tool_options=('-comp' 'zstd' '-Xcompression-level' '19' '-b' '1M')
# In every boot entry. In this order: half of the memory may hold changes; the image
# stays on the medium; no partition, swap or hibernated system of this computer is
# used by itself, and RAID arrays start read-only; no questions at the first start; no
# crash dumps into EFI variables; no login over sockets.
kernel_params_x86_64="cow_spacesize=50% copytoram=n systemd.gpt_auto=no systemd.swap=no noresume md_mod.start_ro=1 systemd.firstboot=no efi_pstore.pstore_disable=1 systemd.ssh_auto=no quiet loglevel=4${AIOS_KERNEL_WORDS:+ $AIOS_KERNEL_WORDS}"
file_permissions=(
  ["/etc/sudoers.d/"]="0:0:750"
  ["/etc/sudoers.d/aios-live"]="0:0:440"
)
