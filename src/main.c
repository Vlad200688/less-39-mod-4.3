#include <stdio.h>
#include <string.h>
#include <time.h>
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_timer.h"
#include <assert.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "freertos/queue.h"
#include <ssd1306.h> 

#define I2C_PORT I2C_NUM_0
#define I2C_SDA GPIO_NUM_5
#define I2C_SCL GPIO_NUM_4
#define I2C_FREQ_HZ 100000
#define OLED_SIZE I2C_SSD1306_128x32_CONFIG_DEFAULT

static const char *TAG = "OLED SSD1306 lib";
static i2c_master_bus_handle_t i2c0_bus_hdl = NULL;
static i2c_master_dev_handle_t ds1307_dev_hdl = NULL;

static QueueHandle_t s_tick_q = NULL;

static esp_timer_handle_t s_timer = NULL;

ssd1306_config_t dev_cfg = OLED_SIZE;
ssd1306_handle_t dev_hdl = NULL;

#define DS1307_ADDR 0x68

static uint8_t bcd2bin(uint8_t v) { return (v >> 4) * 10 + (v & 0x0F); } 

static esp_err_t ds1307_read(uint8_t reg, uint8_t *data, size_t len)
{
  return i2c_master_transmit_receive(ds1307_dev_hdl, &reg, 1, data, len, 200);
}

static esp_err_t ds1307_write(uint8_t reg, const uint8_t *data, size_t len)
{
  uint8_t buf[1 + 16];
  if (len > 16)
    return ESP_ERR_INVALID_SIZE;

  buf[0] = reg;
  memcpy(&buf[1], data, len);

  return i2c_master_transmit(ds1307_dev_hdl, buf, 1 + len, 200);
}

static esp_err_t ds1307_ensure_running(void)
{
  uint8_t sec;
  esp_err_t err = ds1307_read(0x00, &sec, 1);
  if (err != ESP_OK)
    return err;

  if (sec & 0x80)
  {
    sec &= ~0x80;
    return ds1307_write(0x00, &sec, 1);
  }
  return ESP_OK;
}

static esp_err_t ds1307_get_time(struct tm *t)
{
  uint8_t r[7];
  esp_err_t err = ds1307_read(0x00, r, 7);
  if (err != ESP_OK)
    return err;

  uint8_t sec = r[0] & 0x7F;
  uint8_t min = r[1];
  uint8_t hour = r[2] & 0x3F;
  uint8_t wday = r[3] & 0x07;
  uint8_t mday = r[4];
  uint8_t mon = r[5];
  uint8_t year = r[6];

  t->tm_sec = bcd2bin(sec);
  t->tm_min = bcd2bin(min);
  t->tm_hour = bcd2bin(hour);
  t->tm_mday = bcd2bin(mday);
  t->tm_mon = bcd2bin(mon) - 1;
  t->tm_year = bcd2bin(year) + 100;

  if (wday >= 1 && wday <= 7)
    t->tm_wday = wday - 1;
  else
    t->tm_wday = 0;

  return ESP_OK;
}

static void oled_show_time_date(const char *date_line, const char *time_line)
{
  ssd1306_clear_display(dev_hdl, false);
  ssd1306_display_text(dev_hdl, 0, date_line, false);
  ssd1306_display_text(dev_hdl, 2, time_line, false);
}

static const char *wday3(int wday_0_6)
{
  static const char *WD[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  if (wday_0_6 < 0 || wday_0_6 > 6)
    return "HZ";
  return WD[wday_0_6];
}

static void timer_cb(void *arg)
{
  (void)arg;
  uint8_t v = 1;
  xQueueOverwrite(s_tick_q, &v);
}

static void display_task(void *arg)
{
  (void)arg;
  uint8_t v;

  v = 1;
  xQueueOverwrite(s_tick_q, &v);

  while (1)
  {
    xQueueReceive(s_tick_q, &v, portMAX_DELAY);
    struct tm now = {0};
    if (ds1307_get_time(&now) == ESP_OK)
    {

      char lineH[64];
      char lineD[64];

      snprintf(lineH, sizeof(lineH), "%02d:%02d:%02d",
               now.tm_hour, now.tm_min, now.tm_sec);

      snprintf(lineD, sizeof(lineD), "%s %02d.%02d.%04d",
               wday3(now.tm_wday),
               now.tm_mday, now.tm_mon + 1, now.tm_year + 1900);

      oled_show_time_date(lineD, lineH);
    }
  }
}

void app_main(void)
{
  i2c_master_bus_config_t i2c0_bus_cfg = {
      .clk_source = I2C_CLK_SRC_DEFAULT,
      .i2c_port = I2C_PORT,
      .scl_io_num = I2C_SCL,
      .sda_io_num = I2C_SDA,
      .glitch_ignore_cnt = 7,
      .flags.enable_internal_pullup = false,
  };
  ESP_ERROR_CHECK(i2c_new_master_bus(&i2c0_bus_cfg, &i2c0_bus_hdl));

  i2c_device_config_t ds_cfg = {
      .dev_addr_length = I2C_ADDR_BIT_LEN_7,
      .device_address = DS1307_ADDR,
      .scl_speed_hz = I2C_FREQ_HZ,
  };

  ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c0_bus_hdl, &ds_cfg, &ds1307_dev_hdl));
  ESP_ERROR_CHECK(ds1307_ensure_running());

  ssd1306_init(i2c0_bus_hdl, &dev_cfg, &dev_hdl);
  ssd1306_clear_display(dev_hdl, false);

  s_tick_q = xQueueCreate(1, sizeof(uint8_t));
  if (!s_tick_q)
  {
    ESP_LOGE(TAG, "xQueueCreate failed");
    return;
  }
  xTaskCreate(display_task, "display_task", 4096, NULL, 5, NULL);

  const esp_timer_create_args_t tcfg = {
      .callback = &timer_cb,
      .name = "tick_1hz",
  };

  ESP_ERROR_CHECK(esp_timer_create(&tcfg, &s_timer));
  ESP_ERROR_CHECK(esp_timer_start_periodic(s_timer, 1000000));
}