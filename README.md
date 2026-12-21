# Nura (postmarketOS) port for Lenovo K6 Note (`lenovo-karatep`)

`pmaports` package overlay for **Lenovo K6 Note (`karatep` / `K53a48`)** using the
mainline Linux 7.1.3 tree (`https://github.com/mohamed4k-1/linux`, branch `msm89x7/7.1.3`).

## Packages

* `device/testing/device-lenovo-karatep` — `deviceinfo`, `modules-initfs`, capacitive navkey bridge, dual-tone torch sync, `spidev.bufsiz=16384`, SoftISP camera tuning YAMLs, `fprintd` drop-in, `polkit-1` PAM override, `karatep-fprint-unlock` touch-to-unlock service, dependencies (`fprintd`, `fprintd-pam`, `fprintd-systemd`, `libfprint>=1.94.100`, `lk2nd-msm8952`, `soc-qcom-msm89x7`, `msm-firmware-loader`, `firmware-qcom-adreno-a530`)
* `device/testing/libfprint-lenovo-karatep` — `libfprint` `1.94.100` override built from `gotenksIN/libfprint-fpc-disum` with `fpc1022_spi.c` + `SIGFM`
* `device/testing/linux-lenovo-karatep` — Linux 7.1.3 kernel + `config-lenovo-karatep.aarch64`
* `device/testing/alsa-ucm-conf-lenovo-karatep` — `lenovo-karatep` ALSA UCM2 profile (`HiFi.conf`) alongside `soc-qcom-msm89x7-ucm`
* `device/testing/iio-sensor-proxy-lenovo-karatep` — `iio-sensor-proxy` with buffered QCOM proximity support

## Hardware Status

* **Working / verified in mainline 7.1.3:**
  * Display + backlight (`pmi8950_wled`), Touch (`ft5306`), Capacitive nav keys (`karatep-navkeys`), Volume/Power keys
  * Audio (`aw87319` + ADSP UCM2), Wi-Fi (`wcn36xx`), Bluetooth, Modem, USB OTG, Haptics (`pmi8950_haptics`), Venus video (`1d00000.venus`)
  * ADSP IIO sensors (`accel`, `gyro`, `mag`, `prox`, secondary ambient light sensor)
  * Dual-tone flash LED (`amber:flash` `led@0` + `white:torch` `led@1`, mirrored by `karatep-dual-torch.service`)
  * Front camera (`imx219`, `3280x2464` @ 14.53 fps, `rotation = <90>`, SoftISP `imx219.yaml`)
  * Rear camera (`samsung,s5k3p3sx`, `4608x3456` @ 30.02 fps, `rotation = <270>`, SoftISP `s5k3p3sx.yaml`); `dw9767` VCM ACKed at `0x0c` on `cci_i2c0` and wired with `dongwoon,dw9768` (`CONFIG_VIDEO_DW9768=m` pending next kernel build)
  * Fingerprint (`FPC1022/1035`, `HWID = 0x0121`, `112x88` @ 508 dpi): `spi@7af6000` is TrustZone XPU-locked, so `gpio20..23` are driven via `spi-gpio` + `/dev/spidev0.0` (`bufsiz=16384`) with `gpio8` reset / `gpio9` IRQ; packaged out-of-the-box via `device/testing/libfprint-lenovo-karatep` (`libfprint-1.94.100`, `fpc1022_spi` + `SIGFM`, scores `39/10` and `553/10` match vs `0/10` wrong finger), `karatep-fprint-unlock.service` (touch-to-unlock + screen wake from screen-off on Phosh), and `/etc/pam.d/polkit-1`
* **Remaining / known limitations:**
  * Fingerprint enrollment is CLI-only (`sudo fprintd-enroll -f right-index-finger user`) because GNOME Settings hides the Fingerprint row without `org.gnome.login-screen`; touch-to-unlock wakes from screen-off (deep-suspend `gpio9` IRQ wake is not wired yet)
  * Rear camera binned preview mode in `s5k2xx.c` (SoftISP debayering 16 MP on Adreno 505 currently runs ~49 ms/frame in Snapshot)
  * Native `leds-group-multicolor` DTS binding (`CONFIG_LEDS_GROUP_MULTICOLOR=m` enabled for next kernel build) to replace `karatep-dual-torch.service`
  * Adreno 505 GTK/UI: `soc-qcom-msm89x7` ships `GSK_RENDERER=cairo` (`adreno-quirks.sh`).

## Building with `pmbootstrap`

1. Initialize Nura (`pmaports`) with `pmbootstrap init`, then copy or symlink the packages under `device/testing/` into your `pmaports/device/testing/` tree (mapping `iio-sensor-proxy-lenovo-karatep` → `iio-sensor-proxy` and `libfprint-lenovo-karatep` → `libfprint`, or pass `--aports`).
2. If you updated the kernel commit in `device/testing/linux-lenovo-karatep/APKBUILD`, refresh checksums:
   ```sh
   pmbootstrap checksum linux-lenovo-karatep
   pmbootstrap checksum libfprint
   pmbootstrap checksum device-lenovo-karatep
   pmbootstrap checksum alsa-ucm-conf-lenovo-karatep
   pmbootstrap checksum iio-sensor-proxy
   ```
3. Build & install:
   ```sh
   pmbootstrap init   # vendor: lenovo, device: karatep
   pmbootstrap install
   pmbootstrap flasher flash_rootfs
   pmbootstrap flasher flash_kernel
   ```
