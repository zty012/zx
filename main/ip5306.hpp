// ===== IP5306 PMIC driver =====
// Uses lgfx::i2c (register-level I2C) to share I2C_NUM_0 with LGFX touch
// without conflicting with the ESP-IDF I2C driver.
#pragma once

#include <cstdint>
#include <LovyanGFX.hpp>

/**
 * @brief IP5306 PMIC (Power Management IC) I2C Driver
 *
 * Communicates via lgfx::i2c register-level API, sharing the same I2C
 * bus (I2C_NUM_0 / port 0) already initialised by LGFX touch.
 */
class IP5306
{
public:
    /**
     * @param i2c_port I2C port number (default 0, same as LGFX touch).
     * @param addr     7-bit I2C slave address (default 0x75).
     * @param freq     I2C clock speed in Hz (default 400000).
     */
    IP5306(uint8_t i2c_port = 0,
           uint8_t addr = 0x75,
           uint32_t freq = 400000);

    ~IP5306() = default;

    // ---------- Control ----------
    void setBoostMode(bool enable);
    void setChargerMode(bool enable);
    void setPowerOnLoad(bool enable);

    // ---------- Status ----------
    bool isCharging();    // REG_READ0, bit 3
    bool isBatteryFull(); // REG_READ1, bit 3 (1 = full)
    bool isLightLoad();   // REG_READ2, bit 2 (1 = light load)

    // Button events (cleared after read)
    bool shortPressDetected();
    bool longPressDetected();
    bool doublePressDetected();

private:
    void writeReg(uint8_t reg, uint8_t val);
    uint8_t readReg(uint8_t reg);

    uint8_t port_;
    uint8_t addr_;
    uint32_t freq_;

    static constexpr uint8_t SLAVE_ADDR = 0x75;

    // Registers
    static constexpr uint8_t SYS_CTL0 = 0x00;
    static constexpr uint8_t SYS_CTL1 = 0x01;
    static constexpr uint8_t SYS_CTL2 = 0x02;
    static constexpr uint8_t REG_READ0 = 0x70;
    static constexpr uint8_t REG_READ1 = 0x71;
    static constexpr uint8_t REG_READ2 = 0x72;
    static constexpr uint8_t REG_READ3 = 0x77;
};

// ---------- Convenience helpers (owned by ip5306.cpp) ----------

/**
 * @brief Create and initialise the global IP5306 instance.
 *        Shares I2C_NUM_0 with LGFX touch.
 */
void pmic_init(void);

/**
 * @brief Get the global IP5306 instance (may be null if init failed).
 */
IP5306 *pmic_get(void);
