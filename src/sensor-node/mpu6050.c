#include <stdint.h>
#include "mpu6050.h"
#include "driver/i2c_master.h"

#define SDA_GPIO 21
#define SCL_GPIO 22
#define MPU_ADDR 0x68
#define I2C_TIMEOUT_MS 100

#define REG_SMPLRT_DIV 0x19
#define REG_CONFIG 0x1A
#define REG_GYRO_CONFIG 0x1B
#define REG_ACCEL_CONFIG 0x1C
#define REG_ACCEL_XOUT_H 0x3B
#define REG_PWR_MGMT_1 0x6B
#define REG_WHO_AM_I 0x75

#define WAKE_WITH_GYRO_CLOCK 0x01
#define LOWPASS_44HZ 0x03
#define RATE_DIV_50HZ 19
#define GYRO_250DPS 0x00
#define ACCEL_2G 0x00

#define ACCEL_LSB_PER_G 16384.0f
#define GYRO_LSB_PER_DPS 131.0f

static i2c_master_dev_handle_t mpu;

static esp_err_t write_reg(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(mpu, buf, sizeof buf, I2C_TIMEOUT_MS);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *out, size_t n)
{
    return i2c_master_transmit_receive(mpu, &reg, 1, out, n, I2C_TIMEOUT_MS);
}

static float word_at(const uint8_t *bytes)
{
    return (int16_t)(bytes[0] << 8 | bytes[1]);
}

esp_err_t mpu6050_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = SDA_GPIO,
        .scl_io_num = SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = MPU_ADDR,
        .scl_speed_hz = 400000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus, &dev_cfg, &mpu));

    uint8_t who_am_i;
    esp_err_t err = read_regs(REG_WHO_AM_I, &who_am_i, 1);
    if (err != ESP_OK)
        return err;

    ESP_ERROR_CHECK(write_reg(REG_PWR_MGMT_1, WAKE_WITH_GYRO_CLOCK));
    ESP_ERROR_CHECK(write_reg(REG_CONFIG, LOWPASS_44HZ));
    ESP_ERROR_CHECK(write_reg(REG_SMPLRT_DIV, RATE_DIV_50HZ));
    ESP_ERROR_CHECK(write_reg(REG_GYRO_CONFIG, GYRO_250DPS));
    ESP_ERROR_CHECK(write_reg(REG_ACCEL_CONFIG, ACCEL_2G));
    return ESP_OK;
}

esp_err_t mpu6050_read(mpu6050_sample_t *sample)
{
    uint8_t b[14]; // accel xyz, temperature, gyro xyz
    esp_err_t err = read_regs(REG_ACCEL_XOUT_H, b, sizeof b);
    if (err != ESP_OK)
        return err;

    sample->ax = word_at(&b[0]) / ACCEL_LSB_PER_G;
    sample->ay = word_at(&b[2]) / ACCEL_LSB_PER_G;
    sample->az = word_at(&b[4]) / ACCEL_LSB_PER_G;
    sample->gx = word_at(&b[8]) / GYRO_LSB_PER_DPS;
    sample->gy = word_at(&b[10]) / GYRO_LSB_PER_DPS;
    sample->gz = word_at(&b[12]) / GYRO_LSB_PER_DPS;
    return ESP_OK;
}
