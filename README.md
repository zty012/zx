# zx

## GPIO

| 引脚号 | 引脚名称 | 网络连接        | 连接对象                               | 功能描述              | 类型 |
| ------ | -------- | --------------- | -------------------------------------- | --------------------- | ---- |
| 4      | IO4      | TP_INT          | FPC2(触控)-INT                         | 触摸屏中断信号        | 输入 |
| 5      | IO5      | TP_RST          | FPC2(触控)-RST                         | 触摸屏复位信号        | 输出 |
| 6      | IO6      | SDA             | FPC2(触控)-SDA、I2C上拉R10、U4(IP5306) | I²C 数据线            | 双向 |
| 7      | IO7      | SCL             | FPC2(触控)-SCL、I2C上拉R13、U4(IP5306) | I²C 时钟线            | 输出 |
| 8      | IO15     | BUZZ            | Q1(BUZZER驱动)-G极、R7下拉             | 蜂鸣器 PWM 控制       | 输出 |
| 9      | IO16     | PMU_IRQ         | U4(IP5306)-LED3                        | 电源管理 IC 中断输入  | 输入 |
| 10     | IO17     | SD_MOSI         | CARD1(TF)-CMD                          | TF 卡 SPI-MOSI        | 输出 |
| 11     | IO18     | SD_MISO         | CARD1(TF)-DAT0                         | TF 卡 SPI-MISO        | 输入 |
| 12     | IO8      | HALL            | U3(JSM601)-VOUT                        | 霍尔传感器 ADC 输入   | 输入 |
| 17     | IO9      | LCD_DC          | FPC1(ST7796)-RS                        | LCD 数据/命令选择     | 输出 |
| 18     | IO10     | LCD_CS          | FPC1(ST7796)-/CS                       | LCD SPI 片选          | 输出 |
| 19     | IO11     | LCD_MOSI        | FPC1(ST7796)-SDA                       | LCD SPI 数据线        | 输出 |
| 20     | IO12     | LCD_SCLK        | FPC1(ST7796)-/WR                       | LCD SPI 时钟线        | 输出 |
| 21     | IO13     | LCD_RST         | FPC1(ST7796)-/RESET                    | LCD 硬件复位          | 输出 |
| 22     | IO14     | LCD_BL          | R6→Q2-G极(NMOS)→LCD_LEDK               | LCD 背光 PWM 控制     | 输出 |
| 23     | IO21     | SD_SCLK         | CARD1(TF)-CLK                          | TF 卡 SPI 时钟        | 输出 |
| 31     | IO38     | SD_CS           | CARD1(TF)-CD/DAT3                      | TF 卡 SPI 片选        | 输出 |
| 32     | IO39     | GNSS_RST        | U5(ATGM336H)-NRESET                    | GNSS 模块复位         | 输出 |
| 33     | IO40     | GNSS_EN         | U5(ATGM336H)-ON/OFF                    | GNSS 模块使能控制     | 输出 |
| 36     | RXD0     | RXD0（←U5-TXD） | U5(ATGM336H)-TXD                       | UART0 接收（GNSS）    | 输入 |
| 37     | TXD0     | TXD0（→U5-RXD） | U5(ATGM336H)-RXD                       | UART0 发送（GNSS）    | 输出 |
| 38     | IO2      | SD_CD           | CARD1(TF)-CD                           | TF 卡检测信号         | 输入 |
| 39     | IO1      | B_ADC           | R11(10kΩ)→VBAT、R12(10kΩ)→GND          | 电池电压分压 ADC 输入 | 输入 |
