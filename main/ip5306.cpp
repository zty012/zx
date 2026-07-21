#include "ip5306.hpp"
#include "esp_log.h"

static const char *TAG = "IP5306";

// ==================== Constructor ====================

IP5306::IP5306(uint8_t i2c_port, uint8_t addr, uint32_t freq)
    : port_(i2c_port), addr_(addr), freq_(freq)
{
  ESP_LOGI(TAG, "IP5306 on I2C port %d addr 0x%02X freq %lu Hz",
           port_, addr_, (unsigned long)freq_);
}

// ==================== I2C primitives (via lgfx::i2c) ====================

void IP5306::writeReg(uint8_t reg, uint8_t val)
{
  uint8_t buf[2] = {reg, val};
  auto result = lgfx::i2c::transactionWrite(port_, addr_, buf, 2, freq_);
  if (!result.has_value())
  {
    ESP_LOGE(TAG, "writeReg(0x%02X, 0x%02X) failed", reg, val);
  }
}

uint8_t IP5306::readReg(uint8_t reg)
{
  uint8_t val = 0;
  auto result = lgfx::i2c::transactionWriteRead(
      port_, addr_, &reg, 1, &val, 1, freq_);
  if (!result.has_value())
  {
    ESP_LOGE(TAG, "readReg(0x%02X) failed", reg);
  }
  return val;
}

// ==================== Control ====================

void IP5306::setBoostMode(bool enable)
{
  uint8_t v = readReg(SYS_CTL0);
  if (enable)
    v |= (1 << 5);
  else
    v &= ~(1 << 5);
  writeReg(SYS_CTL0, v);
}

void IP5306::setChargerMode(bool enable)
{
  uint8_t v = readReg(SYS_CTL0);
  if (enable)
    v |= (1 << 4);
  else
    v &= ~(1 << 4);
  writeReg(SYS_CTL0, v);
}

void IP5306::setPowerOnLoad(bool enable)
{
  uint8_t v = readReg(SYS_CTL0);
  if (enable)
    v |= (1 << 2);
  else
    v &= ~(1 << 2);
  writeReg(SYS_CTL0, v);
}

// ==================== Status ====================

bool IP5306::isCharging()
{
  return (readReg(REG_READ0) >> 3) & 1;
}

bool IP5306::isBatteryFull()
{
  return (readReg(REG_READ1) >> 3) & 1;
}

bool IP5306::isLightLoad()
{
  return (readReg(REG_READ2) >> 2) & 1;
}

// ==================== Button events ====================

bool IP5306::shortPressDetected()
{
  return readReg(REG_READ3) & 1;
}

bool IP5306::longPressDetected()
{
  return (readReg(REG_READ3) >> 1) & 1;
}

bool IP5306::doublePressDetected()
{
  return (readReg(REG_READ3) >> 2) & 1;
}

// ==================== Global PMIC instance ====================

static IP5306 *s_pmu = nullptr;

void pmic_init(void)
{
  s_pmu = new IP5306(0, 0x75, 400000); // I2C_NUM_0, shared with LGFX touch
  if (s_pmu)
  {
    s_pmu->setChargerMode(true);
    s_pmu->setBoostMode(true);
    ESP_LOGI(TAG, "IP5306 initialised (global instance)");
  }
}

IP5306 *pmic_get(void)
{
  return s_pmu;
}
