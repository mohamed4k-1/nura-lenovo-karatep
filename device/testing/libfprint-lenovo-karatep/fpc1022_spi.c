/*
 * Fingerprint Cards FPC1022/1035 SPI (spidev + gpiochip) driver for libfprint
 *
 * Designed for devices where the sensor is wired on a Linux spidev bus
 * (including spi-gpio on SoCs whose BLSP SPI controller is TrustZone-locked)
 * with active-low reset and active-high IRQ on /dev/gpiochip0.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#define FP_COMPONENT "fpc1022_spi"

#include "drivers_api.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <math.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* Sensor geometry (FPC1022 / FPC1035, HWID 0x0121) */
#define FPC_WIDTH              112
#define FPC_HEIGHT             88
#define FPC_IMG_SIZE           (FPC_WIDTH * FPC_HEIGHT)
#define FPC_SCALE              2
#define FPC_SCALED_WIDTH       (FPC_WIDTH * FPC_SCALE)
#define FPC_SCALED_HEIGHT      (FPC_HEIGHT * FPC_SCALE)

/* Lenovo K6 Note (karatep) GPIO lines on gpiochip0 */
#define FPC_GPIOCHIP_PATH      "/dev/gpiochip0"
#define FPC_RESET_GPIO         8
#define FPC_IRQ_GPIO           9

#define FPC_SPI_SPEED_HZ       5000000
#define FPC_SCORE_THRESHOLD    10
#define FPC_NR_ENROLL_STAGES   5

/* FPC102x commands / registers */
#define FPC_CMD_FINGER_QUERY   0x20
#define FPC_CMD_CAPTURE_IMAGE  0xC0
#define FPC_CMD_READ_IMAGE     0xC4

#define FPC_REG_FPC_STATUS     0x14
#define FPC_REG_READ_CLR_IRQ   0x1C
#define FPC_REG_IMG_CAPT_SIZE  0x54
#define FPC_REG_ADC_SHIFT_GAIN 0xA0
#define FPC_REG_PXL_CTRL       0xA8
#define FPC_REG_FNGR_PRESENT   0xD4
#define FPC_REG_HWID           0xFC

#define FPC_DEFAULT_SHIFT      6
#define FPC_DEFAULT_GAIN       2
#define FPC_DEFAULT_PXL_CTRL   0x1E

/* Finger-presence thresholds on 8-bit frame std deviation */
#define FPC_TOUCH_STD_ON       4.5
#define FPC_TOUCH_STD_OFF      3.0

struct _FpiDeviceFpc1022Spi
{
  FpImageDevice parent;

  int           spi_fd;
  int           chip_fd;
  int           rst_fd;
  int           irq_fd;

  guint         poll_source_id;
  guint8        adc_shift;
  guint8        adc_gain;
  gboolean      awaiting_on;
  gboolean      awaiting_off;
  gboolean      capturing;
  gboolean      active;
  gboolean      deactivating;
};

G_DECLARE_FINAL_TYPE (FpiDeviceFpc1022Spi, fpi_device_fpc1022_spi, FPI,
                      DEVICE_FPC1022_SPI, FpImageDevice)
G_DEFINE_TYPE (FpiDeviceFpc1022Spi, fpi_device_fpc1022_spi, FP_TYPE_IMAGE_DEVICE)

static const FpIdEntry fpc1022_spi_id_table[] = {
  { .udev_types = FPI_DEVICE_UDEV_SUBTYPE_SPIDEV, .spi_acpi_id = "spi-gpio-fpc" },
  { .udev_types = 0 }
};

static int
fpc_gpio_req (int chip_fd, guint32 line, gboolean output, guint8 init_val, const char *label)
{
  struct gpiohandle_request req;

  memset (&req, 0, sizeof (req));
  req.lineoffsets[0] = line;
  req.flags = output ? GPIOHANDLE_REQUEST_OUTPUT : GPIOHANDLE_REQUEST_INPUT;
  req.default_values[0] = init_val;
  req.lines = 1;
  g_strlcpy (req.consumer_label, label, sizeof (req.consumer_label));

  if (ioctl (chip_fd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0)
    return -errno;

  return req.fd;
}

static int
fpc_gpio_set (int fd, guint8 val)
{
  struct gpiohandle_data data;

  memset (&data, 0, sizeof (data));
  data.values[0] = val ? 1 : 0;
  if (ioctl (fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data) < 0)
    return -errno;

  return 0;
}

static int
fpc_gpio_get (int fd)
{
  struct gpiohandle_data data;

  memset (&data, 0, sizeof (data));
  if (ioctl (fd, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &data) < 0)
    return -errno;

  return data.values[0];
}

static int
fpc_spi_xfer (FpiDeviceFpc1022Spi *self, const guint8 *tx, guint8 *rx, gsize len)
{
  struct spi_ioc_transfer tr;

  memset (&tr, 0, sizeof (tr));
  tr.tx_buf = (guint64) (uintptr_t) tx;
  tr.rx_buf = (guint64) (uintptr_t) rx;
  tr.len = (guint32) len;
  tr.speed_hz = FPC_SPI_SPEED_HZ;
  tr.bits_per_word = 8;

  if (ioctl (self->spi_fd, SPI_IOC_MESSAGE (1), &tr) < 0)
    return -errno;

  return 0;
}

static int
fpc_hw_reset (FpiDeviceFpc1022Spi *self)
{
  if (fpc_gpio_set (self->rst_fd, 1) < 0)
    return -EIO;
  g_usleep (10000);
  if (fpc_gpio_set (self->rst_fd, 0) < 0)
    return -EIO;
  g_usleep (10000);
  if (fpc_gpio_set (self->rst_fd, 1) < 0)
    return -EIO;
  g_usleep (20000);
  return 0;
}

static int
fpc_write_adc (FpiDeviceFpc1022Spi *self, guint8 shift, guint8 gain)
{
  guint8 tx_pxl[3] = { FPC_REG_PXL_CTRL, 0x0F, FPC_DEFAULT_PXL_CTRL };
  guint8 rx_pxl[3] = { 0 };
  guint8 tx_adc[3] = { FPC_REG_ADC_SHIFT_GAIN, shift, gain };
  guint8 rx_adc[3] = { 0 };
  int ret;

  ret = fpc_spi_xfer (self, tx_pxl, rx_pxl, sizeof (tx_pxl));
  if (ret < 0)
    return ret;

  ret = fpc_spi_xfer (self, tx_adc, rx_adc, sizeof (tx_adc));
  if (ret < 0)
    return ret;

  self->adc_shift = shift;
  self->adc_gain = gain;
  return 0;
}

static int
fpc_query_finger_present (FpiDeviceFpc1022Spi *self, guint16 *out_mask)
{
  guint8 tx_clr[2] = { FPC_REG_READ_CLR_IRQ, 0x00 };
  guint8 rx_clr[2] = { 0 };
  guint8 tx_qry[1] = { FPC_CMD_FINGER_QUERY };
  guint8 rx_qry[1] = { 0 };
  guint8 tx_st[3] = { FPC_REG_FNGR_PRESENT, 0x00, 0x00 };
  guint8 rx_st[3] = { 0 };
  int i, ret;

  fpc_spi_xfer (self, tx_clr, rx_clr, sizeof (tx_clr));

  ret = fpc_spi_xfer (self, tx_qry, rx_qry, sizeof (tx_qry));
  if (ret < 0)
    return ret;

  for (i = 0; i < 40; i++)
    {
      if (fpc_gpio_get (self->irq_fd) > 0)
        break;
      g_usleep (1000);
    }

  fpc_spi_xfer (self, tx_clr, rx_clr, sizeof (tx_clr));

  ret = fpc_spi_xfer (self, tx_st, rx_st, sizeof (tx_st));
  if (ret < 0)
    return ret;

  if (out_mask)
    *out_mask = ((guint16) rx_st[1] << 8) | rx_st[2];

  return 0;
}

static int
fpc_read_frame (FpiDeviceFpc1022Spi *self, guint8 *out_pixels)
{
  guint8 tx_clr[2] = { FPC_REG_READ_CLR_IRQ, 0x00 };
  guint8 rx_clr[2] = { 0 };
  guint8 tx_cap[1] = { FPC_CMD_CAPTURE_IMAGE };
  guint8 rx_cap[1] = { 0 };
  guint8 tx_img[2 + FPC_IMG_SIZE];
  guint8 rx_img[2 + FPC_IMG_SIZE];
  int i, ret;

  fpc_spi_xfer (self, tx_clr, rx_clr, sizeof (tx_clr));

  ret = fpc_spi_xfer (self, tx_cap, rx_cap, sizeof (tx_cap));
  if (ret < 0)
    return ret;

  for (i = 0; i < 100; i++)
    {
      if (fpc_gpio_get (self->irq_fd) > 0)
        break;
      g_usleep (1000);
    }

  fpc_spi_xfer (self, tx_clr, rx_clr, sizeof (tx_clr));

  memset (tx_img, 0, sizeof (tx_img));
  tx_img[0] = FPC_CMD_READ_IMAGE;
  ret = fpc_spi_xfer (self, tx_img, rx_img, sizeof (tx_img));
  if (ret < 0)
    return ret;

  memcpy (out_pixels, rx_img + 2, FPC_IMG_SIZE);
  return 0;
}

static void
fpc_frame_stats (const guint8 *pixels, guint8 *out_min, guint8 *out_max, double *out_avg, double *out_std)
{
  guint8 mn = 255, mx = 0;
  double sum = 0.0, sq = 0.0;
  gsize i;

  for (i = 0; i < FPC_IMG_SIZE; i++)
    {
      guint8 p = pixels[i];
      if (p < mn) mn = p;
      if (p > mx) mx = p;
      sum += p;
    }

  double avg = sum / FPC_IMG_SIZE;
  for (i = 0; i < FPC_IMG_SIZE; i++)
    {
      double d = (double) pixels[i] - avg;
      sq += d * d;
    }

  if (out_min) *out_min = mn;
  if (out_max) *out_max = mx;
  if (out_avg) *out_avg = avg;
  if (out_std) *out_std = sqrt (sq / FPC_IMG_SIZE);
}

static FpImage *
fpc_build_image (const guint8 *pixels)
{
  FpImage *img = fp_image_new (FPC_SCALED_WIDTH, FPC_SCALED_HEIGHT);
  guint8 mn, mx;
  double avg, std;
  double norm[FPC_IMG_SIZE];
  int x, y;

  fpc_frame_stats (pixels, &mn, &mx, &avg, &std);
  double span = (mx > mn) ? (double) (mx - mn) : 1.0;

  for (int i = 0; i < FPC_IMG_SIZE; i++)
    norm[i] = ((double) (pixels[i] - mn) * 255.0) / span;

  /* Bilinear 2x upscale to 224x176 for SIGFM keypoint extraction */
  for (y = 0; y < FPC_SCALED_HEIGHT; y++)
    {
      double sy = ((double) y) * (FPC_HEIGHT - 1) / (FPC_SCALED_HEIGHT - 1);
      int y0 = (int) sy;
      int y1 = MIN (y0 + 1, FPC_HEIGHT - 1);
      double fy = sy - y0;

      for (x = 0; x < FPC_SCALED_WIDTH; x++)
        {
          double sx = ((double) x) * (FPC_WIDTH - 1) / (FPC_SCALED_WIDTH - 1);
          int x0 = (int) sx;
          int x1 = MIN (x0 + 1, FPC_WIDTH - 1);
          double fx = sx - x0;

          double v00 = norm[y0 * FPC_WIDTH + x0];
          double v10 = norm[y0 * FPC_WIDTH + x1];
          double v01 = norm[y1 * FPC_WIDTH + x0];
          double v11 = norm[y1 * FPC_WIDTH + x1];
          double v = (v00 * (1.0 - fx) + v10 * fx) * (1.0 - fy) +
                     (v01 * (1.0 - fx) + v11 * fx) * fy;

          int iv = CLAMP ((int) (v + 0.5), 0, 255);
          img->data[y * FPC_SCALED_WIDTH + x] = (guint8) iv;
        }
    }

  img->flags |= FPI_IMAGE_COLORS_INVERTED;
  return img;
}

static void
fpc_stop_poll (FpiDeviceFpc1022Spi *self)
{
  if (self->poll_source_id)
    {
      g_source_remove (self->poll_source_id);
      self->poll_source_id = 0;
    }
}

static gboolean
fpc_poll_cb (gpointer user_data)
{
  FpImageDevice *dev = FP_IMAGE_DEVICE (user_data);
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);
  guint8 raw[FPC_IMG_SIZE];
  guint8 mn, mx;
  double avg, std;

  if (!self->active || self->deactivating)
    {
      self->poll_source_id = 0;
      return G_SOURCE_REMOVE;
    }

  if (self->awaiting_on)
    {
      guint16 mask = 0;

      if (fpc_query_finger_present (self, &mask) < 0)
        {
          fp_warn ("Failed to query finger presence");
          return G_SOURCE_CONTINUE;
        }

      if (__builtin_popcount (mask) >= 10)
        {
          self->awaiting_on = FALSE;
          self->poll_source_id = 0;
          fpi_image_device_report_finger_status (dev, TRUE);
          return G_SOURCE_REMOVE;
        }
      return G_SOURCE_CONTINUE;
    }

  if (self->capturing)
    {
      /* Always start from default ADC shift/gain; never leak tuned shift across taps */
      guint8 shift = FPC_DEFAULT_SHIFT;
      guint8 gain = FPC_DEFAULT_GAIN;
      int tries;

      fpc_write_adc (self, shift, gain);
      if (fpc_read_frame (self, raw) < 0)
        return G_SOURCE_CONTINUE;

      fpc_frame_stats (raw, &mn, &mx, &avg, &std);

      for (tries = 0; tries < 3 && (avg < 50.0 || avg > 205.0); tries++)
        {
          if (avg < 50.0 && shift > 1)
            shift--;
          else if (avg > 205.0 && shift < 14)
            shift++;
          else
            break;

          fpc_write_adc (self, shift, gain);
          if (fpc_read_frame (self, raw) < 0)
            break;
          fpc_frame_stats (raw, &mn, &mx, &avg, &std);
        }

      /* Restore default ADC config immediately so next finger query is consistent */
      fpc_write_adc (self, FPC_DEFAULT_SHIFT, FPC_DEFAULT_GAIN);

      self->capturing = FALSE;
      self->poll_source_id = 0;

      if (std < FPC_TOUCH_STD_OFF)
        {
          fpi_image_device_retry_scan (dev, FP_DEVICE_RETRY_REMOVE_FINGER);
          return G_SOURCE_REMOVE;
        }

      fpi_image_device_image_captured (dev, fpc_build_image (raw));
      return G_SOURCE_REMOVE;
    }

  if (self->awaiting_off)
    {
      guint16 mask = 0;

      if (fpc_query_finger_present (self, &mask) < 0)
        {
          fp_warn ("Failed to query finger absence");
          return G_SOURCE_CONTINUE;
        }

      if (__builtin_popcount (mask) <= 1)
        {
          self->awaiting_off = FALSE;
          self->poll_source_id = 0;
          fpi_image_device_report_finger_status (dev, FALSE);
          return G_SOURCE_REMOVE;
        }
      return G_SOURCE_CONTINUE;
    }

  self->poll_source_id = 0;
  return G_SOURCE_REMOVE;
}

static void
fpc_start_poll (FpiDeviceFpc1022Spi *self, guint interval_ms)
{
  fpc_stop_poll (self);
  self->poll_source_id = g_timeout_add (interval_ms, fpc_poll_cb, self);
}

static void
fpc1022_spi_open (FpImageDevice *dev)
{
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);
  const gchar *spidev_path;
  GError *error = NULL;
  guint8 mode = 0, bpw = 8;
  guint32 speed = FPC_SPI_SPEED_HZ;
  guint8 tx_hwid[3] = { FPC_REG_HWID, 0x00, 0x00 };
  guint8 rx_hwid[3] = { 0 };
  guint16 hwid;

  spidev_path = fpi_device_get_udev_data (FP_DEVICE (dev), FPI_DEVICE_UDEV_SUBTYPE_SPIDEV);
  if (!spidev_path)
    {
      error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Missing spidev udev path");
      fpi_image_device_open_complete (dev, error);
      return;
    }

  self->spi_fd = open (spidev_path, O_RDWR);
  if (self->spi_fd < 0)
    {
      g_set_error (&error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Failed to open %s", spidev_path);
      fpi_image_device_open_complete (dev, error);
      return;
    }

  ioctl (self->spi_fd, SPI_IOC_WR_MODE, &mode);
  ioctl (self->spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bpw);
  ioctl (self->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed);

  self->chip_fd = open (FPC_GPIOCHIP_PATH, O_RDONLY);
  if (self->chip_fd < 0)
    {
      g_set_error (&error, G_IO_ERROR, g_io_error_from_errno (errno),
                   "Failed to open %s", FPC_GPIOCHIP_PATH);
      goto err_close;
    }

  self->rst_fd = fpc_gpio_req (self->chip_fd, FPC_RESET_GPIO, TRUE, 1, "fpc1022_rst");
  self->irq_fd = fpc_gpio_req (self->chip_fd, FPC_IRQ_GPIO, FALSE, 0, "fpc1022_irq");
  if (self->rst_fd < 0 || self->irq_fd < 0)
    {
      error = fpi_device_error_new_msg (FP_DEVICE_ERROR_GENERAL, "Failed to request FPC GPIOs");
      goto err_close;
    }

  if (fpc_hw_reset (self) < 0 ||
      fpc_spi_xfer (self, tx_hwid, rx_hwid, sizeof (tx_hwid)) < 0)
    {
      error = fpi_device_error_new_msg (FP_DEVICE_ERROR_PROTO, "Failed to communicate with FPC sensor");
      goto err_close;
    }

  hwid = ((guint16) rx_hwid[1] << 8) | rx_hwid[2];
  fp_info ("FPC1022 SPI sensor HWID: 0x%04x (%s)", hwid, spidev_path);
  if ((hwid & 0xFF00) != 0x0100 && (hwid & 0xFF00) != 0x0200)
    {
      error = fpi_device_error_new_msg (FP_DEVICE_ERROR_NOT_SUPPORTED,
                                        "Unexpected FPC HWID: 0x%04x", hwid);
      goto err_close;
    }

  fpc_write_adc (self, FPC_DEFAULT_SHIFT, FPC_DEFAULT_GAIN);
  fpi_image_device_open_complete (dev, NULL);
  return;

err_close:
  if (self->irq_fd >= 0) { close (self->irq_fd); self->irq_fd = -1; }
  if (self->rst_fd >= 0) { close (self->rst_fd); self->rst_fd = -1; }
  if (self->chip_fd >= 0) { close (self->chip_fd); self->chip_fd = -1; }
  if (self->spi_fd >= 0) { close (self->spi_fd); self->spi_fd = -1; }
  fpi_image_device_open_complete (dev, error);
}

static void
fpc1022_spi_close (FpImageDevice *dev)
{
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);

  fpc_stop_poll (self);
  if (self->irq_fd >= 0) { close (self->irq_fd); self->irq_fd = -1; }
  if (self->rst_fd >= 0) { close (self->rst_fd); self->rst_fd = -1; }
  if (self->chip_fd >= 0) { close (self->chip_fd); self->chip_fd = -1; }
  if (self->spi_fd >= 0) { close (self->spi_fd); self->spi_fd = -1; }

  fpi_image_device_close_complete (dev, NULL);
}

static void
fpc1022_spi_activate (FpImageDevice *dev)
{
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);

  self->active = TRUE;
  self->deactivating = FALSE;
  fpc_hw_reset (self);
  fpc_write_adc (self, FPC_DEFAULT_SHIFT, FPC_DEFAULT_GAIN);
  fpi_image_device_activate_complete (dev, NULL);
}

static void
fpc1022_spi_deactivate (FpImageDevice *dev)
{
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);

  self->deactivating = TRUE;
  self->active = FALSE;
  self->awaiting_on = FALSE;
  self->awaiting_off = FALSE;
  self->capturing = FALSE;
  fpc_stop_poll (self);
  fpi_image_device_deactivate_complete (dev, NULL);
}

static void
fpc1022_spi_change_state (FpImageDevice *dev, FpiImageDeviceState state)
{
  FpiDeviceFpc1022Spi *self = FPI_DEVICE_FPC1022_SPI (dev);

  self->awaiting_on = FALSE;
  self->awaiting_off = FALSE;
  self->capturing = FALSE;
  fpc_stop_poll (self);

  if (!self->active || self->deactivating)
    return;

  switch (state)
    {
    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_ON:
      self->awaiting_on = TRUE;
      fpc_start_poll (self, 150);
      break;

    case FPI_IMAGE_DEVICE_STATE_CAPTURE:
      self->capturing = TRUE;
      fpc_start_poll (self, 120);
      break;

    case FPI_IMAGE_DEVICE_STATE_AWAIT_FINGER_OFF:
      self->awaiting_off = TRUE;
      fpc_start_poll (self, 150);
      break;

    case FPI_IMAGE_DEVICE_STATE_ACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_DEACTIVATING:
    case FPI_IMAGE_DEVICE_STATE_INACTIVE:
    case FPI_IMAGE_DEVICE_STATE_IDLE:
    default:
      break;
    }
}

static void
fpi_device_fpc1022_spi_init (FpiDeviceFpc1022Spi *self)
{
  self->spi_fd = -1;
  self->chip_fd = -1;
  self->rst_fd = -1;
  self->irq_fd = -1;
  self->adc_shift = FPC_DEFAULT_SHIFT;
  self->adc_gain = FPC_DEFAULT_GAIN;
}

static void
fpi_device_fpc1022_spi_class_init (FpiDeviceFpc1022SpiClass *klass)
{
  FpDeviceClass *dev_class = FP_DEVICE_CLASS (klass);
  FpImageDeviceClass *img_class = FP_IMAGE_DEVICE_CLASS (klass);

  dev_class->id = "fpc1022_spi";
  dev_class->full_name = "FPC1022/1035 Embedded SPI Fingerprint Sensor";
  dev_class->type = FP_DEVICE_TYPE_UDEV;
  dev_class->id_table = fpc1022_spi_id_table;
  dev_class->scan_type = FP_SCAN_TYPE_PRESS;
  dev_class->nr_enroll_stages = FPC_NR_ENROLL_STAGES;
  dev_class->temp_hot_seconds = -1;

  img_class->img_open = fpc1022_spi_open;
  img_class->img_close = fpc1022_spi_close;
  img_class->activate = fpc1022_spi_activate;
  img_class->deactivate = fpc1022_spi_deactivate;
  img_class->change_state = fpc1022_spi_change_state;

  img_class->img_width = FPC_SCALED_WIDTH;
  img_class->img_height = FPC_SCALED_HEIGHT;
  img_class->algorithm = FPI_DEVICE_ALGO_SIGFM;
  img_class->score_threshold = FPC_SCORE_THRESHOLD;
}
