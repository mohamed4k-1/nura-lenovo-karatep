# FPC1022/1035 SPI Fingerprint (`spi-gpio` + `libfprint` + `SIGFM`)

Lenovo K6 Note (`lenovo-karatep`) has an FPC1022/1035 sensor (`HWID = 0x0121`,
`112x88` @ 508 dpi). Because BLSP2 QUP2 (`spi@7af6000`) is XPU-locked by
TrustZone, the mainline DTS exposes `gpio20..23` via `spi-gpio`
(`/dev/spidev0.0`, `bufsiz=16384`), with active-low reset on `gpio8` and
active-high IRQ on `gpio9`.

## Contents

* `fpc1022_spi.c` — `libfprint` `FpImageDevice` driver using `/dev/spidev0.0`,
  `/dev/gpiochip0`, hardware finger-present query (`0x20`/`0xD4`), per-capture
  ADC shift auto-tuning (restored to `shift=6` after each capture), bilinear 2x
  upscale (`224x176`), and `FPI_DEVICE_ALGO_SIGFM` (`score_threshold = 10`).
* `libfprint-fpc1022-spi-meson.patch` — registers `fpc1022_spi` (with
  `'sigfm': true, 'helper': ['udev']`) in `gotenksIN/libfprint-fpc-disum`
  (`1.94.100`).
* `fprint/pam.d/phosh` and `fprint/pam.d/polkit-1` — optional PAM configs enabling
  `pam_fprintd.so max-tries=1 timeout=5` with `pam_unix.so` password fallback
  (leave `/etc/pam.d/sshd` password-only). If using `karatep-fprint-unlock`,
  omit `/etc/pam.d/phosh` so keypad PIN unlock stays instant and doesn't contend
  for `fprintd`'s device claim.
* `karatep-fprint-unlock` and `karatep-fprint-unlock.service` — D-Bus daemon
  watching `systemd-logind` graphical sessions (`LockedHint` and
  `PrepareForSleep`). Runs `fprintd-verify` only while locked and awake, calls
  `Session.Unlock()` on match, and wakes the screen via
  `org.gnome.Mutter.DisplayConfig` (`PowerSaveMode = 0`) and
  `org.gnome.ScreenSaver.SetActive(false)`. Stops polling immediately on unlock
  or suspend.

The `fprintd` systemd drop-in (`karatep-fpc.conf`) allowing `/dev/spidev0.0`
and `/dev/gpiochip0` is installed by `device-lenovo-karatep`.

## Verified Results

* `fprintd-enroll user`: 6/6 flat presses in ~15 s (`right-index-finger`).
* `fprintd-verify user` (enrolled finger): `verify-match` — scores `39/10`
  (`tmpl[1/5]`) and `553/10` (`tmpl[0/5]`).
* `fprintd-verify user` (different finger): `verify-no-match` — score `0/10`
  across all 5 templates.
* `karatep-fprint-unlock.service`: verified live — touch-to-unlock wakes and
  unlocks Phosh directly from screen-off (4/4 consecutive unlocks).
