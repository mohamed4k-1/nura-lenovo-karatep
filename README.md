# Nura (postmarketOS) port for Lenovo K6 Note (`lenovo-karatep`)

`pmaports` package overlay for **Lenovo K6 Note (`karatep` / `K53a48`)** using the
mainline Linux 7.1.3 tree (`https://github.com/mohamed4k-1/linux`, branch `msm89x7/7.1.3`).

## Packages

* `device/testing/device-lenovo-karatep` — `deviceinfo`, `modules-initfs`, dependencies (`lk2nd-msm8952`, `soc-qcom-msm89x7`, `msm-firmware-loader`, `firmware-qcom-adreno-a530`)
* `device/testing/linux-lenovo-karatep` — Linux 7.1.3 kernel + `config-lenovo-karatep.aarch64`
* `device/testing/alsa-ucm-conf-lenovo-karatep` — `lenovo-karatep` ALSA UCM2 profile (`HiFi.conf`) alongside `soc-qcom-msm89x7-ucm`

## Hardware Status

* **Working / wired in mainline 7.1.3:** Display + backlight (`pmi8950_wled`), Touch (`ft5306`), Volume/Power keys, Audio (`aw87319` + ADSP UCM2), Wi-Fi (`wcn36xx`), Bluetooth, Modem, USB OTG, Haptics (`pmi8950_haptics`), Venus video (`1d00000.venus`), 4 ADSP IIO sensors (`accel`, `gyro`, `mag`, `prox`), Flash LED, Front Camera (`imx219`, untested on hardware yet).
* **Not working / unported:**
  * Rear Camera (`Samsung S5K3P3` + `DW9767` VCM) — no mainline V4L2 driver in `drivers/media/i2c/`.
  * Fingerprint (`FPC1020`) — downstream `fpc1020_platform_tee` relies on TrustZone `fpctzappfingerprint` + `/dev/qseecom` ABI.
  * Adreno 505 GTK/UI: `soc-qcom-msm89x7` ships `GSK_RENDERER=cairo` (`adreno-quirks.sh`).

## Building with `pmbootstrap`

1. Initialize Nura (`pmaports`) with `pmbootstrap init`, then copy or symlink these three directories into your `pmaports/device/testing/` tree (or pass `--aports`).
2. If you updated the kernel commit in `device/testing/linux-lenovo-karatep/APKBUILD`, refresh checksums:
   ```sh
   pmbootstrap checksum linux-lenovo-karatep
   pmbootstrap checksum device-lenovo-karatep
   pmbootstrap checksum alsa-ucm-conf-lenovo-karatep
   ```
3. Build & install:
   ```sh
   pmbootstrap init   # vendor: lenovo, device: karatep
   pmbootstrap install
   pmbootstrap flasher flash_rootfs
   pmbootstrap flasher flash_kernel
   ```
