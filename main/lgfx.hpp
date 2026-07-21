#ifndef LGFX_HPP
#define LGFX_HPP

#define LGFX_USE_V1

#include <LovyanGFX.hpp>

class LGFX : public lgfx::LGFX_Device
{
  lgfx::Panel_ST7796 _panel_instance;
  lgfx::Bus_SPI _bus_instance;
  lgfx::Light_PWM _light_instance;
  lgfx::Touch_FT5x06 _touch_instance;

public:
  LGFX(void)
  {
    {
      auto cfg = _bus_instance.config();

      // SPI 总线配置
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 80000000;
      cfg.freq_read = 16000000;
      cfg.dma_channel = SPI_DMA_CH_AUTO;

      cfg.pin_sclk = CONFIG_ZX_LCD_SCLK_GPIO;
      cfg.pin_mosi = CONFIG_ZX_LCD_MOSI_GPIO;
      cfg.pin_miso = -1;
      cfg.pin_dc = CONFIG_ZX_LCD_DC_GPIO;

      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }

    {
      auto cfg = _panel_instance.config();

      cfg.pin_cs = CONFIG_ZX_LCD_CS_GPIO;
      cfg.pin_rst = CONFIG_ZX_LCD_RST_GPIO;
      cfg.pin_busy = -1;

      cfg.panel_width = 320;
      cfg.panel_height = 480;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = false;
      cfg.invert = true;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = false;

      _panel_instance.config(cfg);
    }

    {
      auto cfg = _light_instance.config();

      cfg.pin_bl = CONFIG_ZX_LCD_BL_GPIO;
      cfg.invert = false;
      cfg.freq = 44100;
      cfg.pwm_channel = 7;

      _light_instance.config(cfg);
      _panel_instance.setLight(&_light_instance);
    }

    {
      auto cfg = _touch_instance.config();

      cfg.i2c_port = 0;                     // I2C_NUM_0
      cfg.i2c_addr = 0x38;                  // I2C address of the touch controller
      cfg.pin_sda = CONFIG_ZX_I2C_SDA_GPIO; // SDA
      cfg.pin_scl = CONFIG_ZX_I2C_SCL_GPIO; // SCL
      cfg.pin_int = CONFIG_ZX_TP_INT_GPIO;  // TP_INT
      cfg.pin_rst = CONFIG_ZX_TP_RST_GPIO;  // TP_RST
      cfg.freq = 400000;                    // 400kHz
      cfg.x_min = 0;
      cfg.x_max = 319;
      cfg.y_min = 0;
      cfg.y_max = 479;
      cfg.bus_shared = false;

      _touch_instance.config(cfg);
      _panel_instance.setTouch(&_touch_instance);
    }

    setPanel(&_panel_instance);
  }
};

// ---- LovyanGFX display instance (defined in lgfx.cpp) ----
extern LGFX tft;

#endif
