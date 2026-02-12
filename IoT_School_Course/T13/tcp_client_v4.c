/*
 * SPDX-FileCopyrightText: 2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "sdkconfig.h"
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <errno.h>
#include <arpa/inet.h>
#include "driver/uart.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/adc.h"
#include "driver/ledc.h"
#include "ping/ping_sock.h"
#include "nvs_flash.h" 
#include "nvs.h" 
#include <inttypes.h>
#include <time.h>
#include <sys/time.h>
#include "esp_sntp.h"

#define ID1 0xCA
#define ID2 0xFE

#define IP_PRIMARY   "172.20.10.2"//"148.231.130.229"   
#define IP_FALLBACK "172.20.10.2" 
#define PORT 8277
#define UART_PORT UART_NUM_0
#define BUF_SIZE 128

#define PWM_PIN        18
#define PWM_FREQUENCY  1000
#define PWM_RESOLUTION LEDC_TIMER_8_BIT
#define PWM_MAX_DUTY   255

#define PING_TIMEOUT_MS 5000
#define PING_TARGET "8.8.8.8"

#define GPIO1 18
#define GPIO2 19
#define GPIO3 21
#define GPIO4 22


char command[1024];
int percentage = 0;
bool timerState;
bool manual_override = false;
bool isAck = 0;
bool isKA = 0;
bool stored = 0;
int restart = 0;
int64_t nowR = 0;
uint64_t restartTimer;
int32_t timer_on_seconds = -1;   // -1 = no configurado
int32_t timer_off_seconds = -1;  // -1 = no configurado
uint8_t kaSeconds = 9;
uint8_t configValue=0;
uint8_t pin0State = 0;
uint8_t pin1State = 0;
uint8_t pin2State = 0;
uint8_t pin3State = 0;
uint32_t gpioState = 0;

uint8_t key[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};


typedef struct {
    uint32_t user_id;
    uint8_t resource;
    uint8_t action;
    uint8_t value_lenght;
    uint8_t value[32];
} Message;

typedef enum {
    READ = 0x01,
    WRITE = 0x02,
    CONFIGURE = 0x03,
    ACCESS = 0x04,
    KEEPALIVE = 0x05,
} Actions;

typedef enum {
    LED = 0x01,
    ADC = 0x02,
    PWM = 0x03,
    PIN0 = 0x04,
    PIN1 = 0X05,
    PIN2 = 0X06,
    PIN3 = 0X07,
    KEY = 0x08,
    TIMER = 0x09,
    RESTART = 0x0A,
    ONLED = 0X0B,
    UNDO = 0X0C,
    OFFLED = 0X0D,
    SERVER = 0X0F,
} Resources;


void gpio_init() {
    gpio_set_direction(2, GPIO_MODE_OUTPUT);
    gpio_pullup_en(2);

    gpio_set_direction(PIN0, GPIO_MODE_OUTPUT);
    gpio_pullup_en(PIN0);

    gpio_set_direction(PIN1, GPIO_MODE_OUTPUT);
    gpio_pullup_en(PIN1);

    gpio_set_direction(PIN2, GPIO_MODE_OUTPUT);
    gpio_pullup_en(PIN2);

    gpio_set_direction(PIN3, GPIO_MODE_OUTPUT);
    gpio_pullup_en(PIN3);
    
    
}

void adc_init() {
    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_0);
}

void pwm_init() {
    ledc_timer_config_t timer_conf = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = LEDC_TIMER_0,
        .duty_resolution = PWM_RESOLUTION,
        .freq_hz = PWM_FREQUENCY,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer_conf);

    ledc_channel_config_t channel_conf = {
        .gpio_num = PWM_PIN,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&channel_conf);
}
static void _on_ping_success(esp_ping_handle_t hdl, void *args) {
    uint32_t *count = (uint32_t *)args;
    (*count)++;
}

bool check_internet_connection() {
    printf("Verificando conexión a internet\n");

    ip_addr_t target_addr;
    struct sockaddr_in addr;
    inet_pton(AF_INET, PING_TARGET, &addr.sin_addr);
    target_addr.u_addr.ip4.addr = addr.sin_addr.s_addr;
    target_addr.type = IPADDR_TYPE_V4;

    esp_ping_config_t ping_config = ESP_PING_DEFAULT_CONFIG();
    ping_config.target_addr = target_addr;
    ping_config.count = 3;
    ping_config.timeout_ms = PING_TIMEOUT_MS;
    ping_config.interval_ms = 1000;

    uint32_t received_count = 0;
    esp_ping_callbacks_t cbs = {
        .on_ping_success = _on_ping_success,
        .cb_args = &received_count,
    };

    esp_ping_handle_t ping;
    esp_ping_new_session(&ping_config, &cbs, &ping);
    esp_ping_start(ping);

    vTaskDelay(pdMS_TO_TICKS((PING_TIMEOUT_MS + ping_config.interval_ms) * ping_config.count));

    esp_ping_stop(ping);
    esp_ping_delete_session(ping);

    bool available = (received_count > 0);
    if (available)
        printf("Internet disponible\n");
    else
        printf("Sin conexión a internet\n");

    return available;
}

esp_err_t load_timer_state(bool *state) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        printf("Error al abrir NVS: %s\n", esp_err_to_name(err));
        *state = false; 
        return err;
    }

    int32_t value = 0;
    err = nvs_get_i32(handle, "timer_state", &value);
    if (err == ESP_OK) {
        *state = (value != 0);
        printf("Timer state cargado desde NVS: %d\n", *state);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        printf("Timer state no encontrado en NVS, usando valor por defecto: 0\n");
        *state = false;
        nvs_set_i32(handle, "timer_state", 0);
        nvs_commit(handle);
    } else {
        printf("Error al leer timer_state de NVS: %s\n", esp_err_to_name(err));
        *state = false; 
    }

    nvs_close(handle);
    return ESP_OK; 
}

esp_err_t save_timer_state(bool state) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        printf("Error al abrir NVS: %s\n", esp_err_to_name(err));
        return err;
    }

    int32_t value = state ? 1 : 0;
    err = nvs_set_i32(handle, "timer_state", value);
    if (err != ESP_OK) {
        printf("Error al guardar timer_state en NVS: %s\n", esp_err_to_name(err));
        nvs_close(handle);
        return err;
    }

    err = nvs_commit(handle);
    if (err != ESP_OK) {
        printf("Error al confirmar la escritura en NVS: %s\n", esp_err_to_name(err));
    } else {
        printf("Timer state guardado en NVS: %" PRId32 "\n", value);
    }

    nvs_close(handle);
    return err;
}

esp_err_t save_timer_on(int32_t seconds) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        printf("Error al abrir NVS: %s\n", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_i32(handle, "timer_on", seconds);
    if (err != ESP_OK) {
        printf("Error al guardar timer_on: %s\n", esp_err_to_name(err));
        nvs_close(handle);
        return err;
    }

    err = nvs_commit(handle);
    if (err == ESP_OK) {
        int h = seconds / 3600;
        int m = (seconds % 3600) / 60;
        int s = seconds % 60;
        printf("Timer ON guardado: %02d:%02d:%02d (%" PRId32 " seg)\n", h, m, s, seconds);
    }

    nvs_close(handle);
    return err;
}

esp_err_t save_timer_off(int32_t seconds) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        printf("Error al abrir NVS: %s\n", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_i32(handle, "timer_off", seconds);
    if (err != ESP_OK) {
        printf("Error al guardar timer_off: %s\n", esp_err_to_name(err));
        nvs_close(handle);
        return err;
    }

    err = nvs_commit(handle);
    if (err == ESP_OK) {
        int h = seconds / 3600;
        int m = (seconds % 3600) / 60;
        int s = seconds % 60;
        printf("Timer OFF guardado: %02d:%02d:%02d (%" PRId32 " seg)\n", h, m, s, seconds);
    }

    nvs_close(handle);
    return err;
}

esp_err_t load_timer_on(int32_t *seconds) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        *seconds = -1;
        return err;
    }

    err = nvs_get_i32(handle, "timer_on", seconds);
    if (err == ESP_OK) {
        int h = *seconds / 3600;
        int m = (*seconds % 3600) / 60;
        int s = *seconds % 60;
        printf("Timer ON cargado: %02d:%02d:%02d\n", h, m, s);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        *seconds = -1;
        printf("Timer ON no configurado\n");
    }

    nvs_close(handle);
    return err;
}

esp_err_t load_timer_off(int32_t *seconds) {
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        *seconds = -1;
        return err;
    }

    err = nvs_get_i32(handle, "timer_off", seconds);
    if (err == ESP_OK) {
        int h = *seconds / 3600;
        int m = (*seconds % 3600) / 60;
        int s = *seconds % 60;
        printf("Timer OFF cargado: %02d:%02d:%02d\n", h, m, s);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        *seconds = -1;
        printf("Timer OFF no configurado\n");
    }

    nvs_close(handle);
    return err;
}

void init_sntp(const char* timezone) {
    setenv("TZ", timezone, 1);
    tzset();
    
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.google.com");
    esp_sntp_init();
    
    printf("Esperando sincronización de tiempo...\n");
    
    time_t now = 0;
    struct tm timeinfo = { 0 };
    int retry = 0;
    const int retry_count = 15;
    
    while (sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET && ++retry < retry_count) {
        printf("Esperando sincronización...\n");
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    
    time(&now);
    localtime_r(&now, &timeinfo);
    
    if (timeinfo.tm_year > (2016 - 1900)) {
        printf("Tiempo sincronizado: %02d:%02d:%02d\n", 
               timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    } else {
        printf("No se pudo sincronizar el tiempo\n");
    }
}

int32_t get_seconds_since_midnight(void) {
    time_t now;
    struct tm timeinfo;
    
    time(&now);
    localtime_r(&now, &timeinfo);
    
    int32_t seconds = timeinfo.tm_hour * 3600 + timeinfo.tm_min * 60 + timeinfo.tm_sec;
    
    return seconds;
}


void check_timer_schedule(void) {
    static int32_t last_debug = -10;
    
    if (!timerState) {
        return;
    }
    
    if (timer_on_seconds < 0 && timer_off_seconds < 0) {
        return;
    }
    
    int32_t current_seconds = get_seconds_since_midnight();
    int current_led_state = gpio_get_level(2);
    
    if (current_seconds - last_debug >= 5) {
        int h = current_seconds / 3600;
        int m = (current_seconds % 3600) / 60;
        int s = current_seconds % 60;
        printf("Hora: %02d:%02d:%02d (%ld) | ON:%ld | OFF:%ld | LED:%d | Timer:%d\n",
               h, m, s, (long)current_seconds,
               (long)timer_on_seconds, (long)timer_off_seconds,
               current_led_state, timerState);
        last_debug = current_seconds;
    }
    
    if (timer_on_seconds> timer_off_seconds){
        if (timer_on_seconds < current_seconds && current_seconds > timer_off_seconds){
            gpio_set_level(2, 1);
        } else {
            gpio_set_level(2, 0);
        }
    } else {
    if (timer_on_seconds >= 0) {
        if (current_seconds >= timer_on_seconds && current_seconds < timer_off_seconds) {
            gpio_set_level(2, 1);
        }
    }
    
    if (timer_off_seconds >= 0) {
        if (current_seconds >= timer_off_seconds && current_seconds > timer_on_seconds)   {
            gpio_set_level(2, 0);
        }
    }
}
}



bool binnaryMessage(const uint8_t *buffer, size_t length, Message *msg){

    if (buffer[0]== 0x35 && buffer[1]== 0X01){
        printf("ACK recibido! \n");
        if (isKA){
            kaSeconds = buffer[3];
            isKA = 0;
        }
        isAck=1;
        return false;
    } 
    
    if (buffer[0]!= ID1 && buffer[1] !=ID2){
        printf("Error con la identificacion!\n");
        return false;
    }

    uint8_t mlength = buffer[2];
    if (mlength > 37) {
        printf("Mensaje muy largo\n");
        return false;

    }

    msg -> value_lenght = mlength;

    msg ->user_id = (((uint32_t) buffer[3]<< 24) | 
                    ((uint32_t) buffer[4] << 16) |
                    ((uint32_t) buffer[5] << 8) | 
                    ((uint32_t) buffer[6]));

    uint8_t action = buffer[7];
    msg -> action = (action >> 4) & 0x0F;
    msg -> resource = action & 0x0F;


    memcpy(msg->value, &buffer[8], msg->value_lenght);
    

    return true;
}

size_t answer(uint8_t* response, const uint8_t* value, size_t value_length, bool isNack){
    response[0] = 0x35;
    response[1] = 0X01;
    
    if (isNack){
        memcpy(&response[3], value, value_length);
        return 3;
    } else {
        response[2] = value_length;
        memcpy(&response[3], value, value_length);
        return value_length + 3;
    }
    

    
}

uint32_t bytes_to_uint32(const uint8_t *bytes, size_t length) {
    if (length == 0 || length <= 4) {
        return 0;
    }
    
    uint32_t result = 0;
    for (size_t i = 0; i < length-5; i++) {
        result = (result << 8) | bytes[i];
    }
    
    return result;
}

size_t commands(const Message *msg, uint8_t *response){
    uint8_t response_value[32];
    size_t response_length=1;
    bool isNack=0;

    if (msg->user_id != 0X0013AC0D) {
        printf("User invalido\n");
        response_value[0] = 0xFF;
        return answer(response, response_value, 1, 1);
    }

    if (msg -> action == WRITE){
        switch(msg -> resource){
            case LED:
                if (msg->value_lenght >=1){
                    gpioState = bytes_to_uint32(msg->value, msg->value_lenght);
                    gpio_set_level(2, gpioState? 1:0);
                    manual_override = true;
                    timerState = false;
                    printf ("Led: %d\n",msg->value[0]);
                    response_value[0] = gpio_get_level(2);
                    response_length = 1;
                    //responder
                } 
                break;
            case PWM:
                if (msg->value_lenght >=1){
                    uint32_t pwm_value = bytes_to_uint32(msg->value, msg->value_lenght);
                    percentage = pwm_value > 100 ? 100: pwm_value;
                    int duty = (percentage * PWM_MAX_DUTY) / 100;
                    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
                    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
                    response_value [0] = percentage;
                    response_length=1;
                } 
                break;
            case PIN0:
                if (!pin0State){
                    gpioState = bytes_to_uint32(msg->value, msg->value_lenght);
                    gpio_set_level(2, gpioState? 1:0);
                    printf ("Pin 0: %d\n",msg->value[0]);
                    response_value[0] = gpio_get_level(PIN0);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN1:
                if (!pin1State){
                    gpioState = bytes_to_uint32(msg->value, msg->value_lenght);
                    gpio_set_level(2, gpioState? 1:0);
                    printf ("Pin 1: %d\n",msg->value[0]);
                    response_value[0] = gpio_get_level(PIN1);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN2:
                if (!pin0State){
                    gpioState = bytes_to_uint32(msg->value, msg->value_lenght);
                    gpio_set_level(2, gpioState? 1:0);
                    printf ("Pin 2: %d\n",msg->value[0]);
                    response_value[0] = gpio_get_level(PIN2);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN3:
                if (!pin0State){
                    gpioState = bytes_to_uint32(msg->value, msg->value_lenght);
                    gpio_set_level(2, gpioState? 1:0);
                    printf ("Pin 3: %d\n",msg->value[0]);
                    response_value[0] = gpio_get_level(PIN3);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case TIMER:
                if (msg->value_lenght >=1){
                    uint32_t timer_value = bytes_to_uint32(msg->value, msg->value_lenght);
                    timerState = (timer_value != 0);
                    if (timerState) {
                            manual_override = true;
                    }
                    save_timer_state(timerState);
                    response_value[0] = timerState;
                    response_length =1;

                    printf ("Timer: %lu\n",timer_value);

                } 
                break;
            case ONLED:
                if (msg->value_lenght >=4){
                    int32_t seconds = ((uint32_t)msg->value[0]<<24 |
                                       (uint32_t)msg->value[1]<<16 |
                                       (uint32_t)msg->value[2]<<8 |
                                       (uint32_t)msg->value[3]); 
                    if (seconds >= 0 && seconds < 86400) {  
                                timer_on_seconds = seconds;
                                if (save_timer_on(seconds) == ESP_OK) {
                                    response_value[0] = (seconds >> 24) & 0xFF;
                                    response_value[1] = (seconds >> 16) & 0xFF;
                                    response_value[2] = (seconds >> 8) & 0xFF;
                                    response_value[3] = (seconds) & 0xFF;
                                    response_length = 4;

                                    //sprintf(command, "ACK:%" PRId32, seconds);
                                } else {
                                    response_value[0] = 0xFF;
                                    response_length = 1;
                                    isNack=1;
                                    //sprintf(command, "NACK");
                                }
                            } else {
                                printf("Error: segundos fuera de rango (0-86399)\n");
                                isNack=1;
                                response_value[0] = 0xFF;
                                response_length = 1;

                            }
                } 
                break;
            case OFFLED:
                if (msg->value_lenght >=4){
                    int32_t seconds = ((uint32_t)msg->value[0]<<24 |
                                       (uint32_t)msg->value[1]<<16 |
                                       (uint32_t)msg->value[2]<<8 |
                                       (uint32_t)msg->value[3]); 
                    if (seconds >= 0 && seconds < 86400) {  
                                timer_off_seconds = seconds;
                                if (save_timer_off(seconds) == ESP_OK) {
                                    response_value[0] = (seconds >> 24) & 0xFF;
                                    response_value[1] = (seconds >> 16) & 0xFF;
                                    response_value[2] = (seconds >> 8) & 0xFF;
                                    response_value[3] = (seconds) & 0xFF;
                                    response_length = 4;
                                } else {
                                    response_value[0] = 0xFF;
                                    response_length = 1;
                                    isNack=1;
                                }
                            } else {
                                printf("Error: segundos fuera de rango (0-86399)\n");
                                isNack=1;
                                response_value[0] = 0xFF;
                                response_length = 1;
                            }
                }
                break;
            case RESTART:
                restartTimer = esp_timer_get_time();
                printf("Reinicio activado!\n");
                restart = 1;
                break;
            case UNDO: 
                printf("Reinicio desactivado! \n");
                restart = 0;
                break;
            default:
                response_value[0] = 0xFF;
                response_length = 1;
                isNack=1;
                break;
        }

    } else if (msg -> action == READ){
                switch(msg -> resource){
            case LED:
                response_value[0] = gpio_get_level(2);
                response_length = 1;
                break;
            case ADC:
                uint16_t adc_val = adc1_get_raw(ADC1_CHANNEL_0);
                response_value[0] = (adc_val >> 8) & 0xFF;
                response_value[1] = (adc_val) & 0xFF;
                response_length = 2;
                break;
            case PWM:
                response_value[0] = percentage;
                response_length = 1;
                break;
            case PIN0:
                if (pin0State){
                    response_value[0] = gpio_get_level(PIN0);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN1:
                if (pin1State){
                    response_value[0] = gpio_get_level(PIN1);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN2:
                if (pin2State){
                    response_value[0] = gpio_get_level(PIN2);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case PIN3:
                if (pin3State){
                    response_value[0] = gpio_get_level(PIN3);
                    response_length = 1;

                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case TIMER:
                response_value[0] = timerState;
                response_length = 1;
                break;
            case ONLED:
                if (timer_on_seconds >=0){
                    response_value[0] = (timer_on_seconds>> 24) & 0xFF;
                    response_value[1] = (timer_on_seconds>> 16) & 0xFF;
                    response_value[2] = (timer_on_seconds>> 8) & 0xFF;
                    response_value[3] = (timer_on_seconds) & 0xFF;
                    response_length = 4;
                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            case OFFLED:
                if (timer_off_seconds >=0){
                    response_value[0] = (timer_off_seconds>> 24) & 0xFF;
                    response_value[1] = (timer_off_seconds>> 16) & 0xFF;
                    response_value[2] = (timer_off_seconds>> 8) & 0xFF;
                    response_value[3] = (timer_off_seconds) & 0xFF;
                    response_length = 4;
                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                break;
            default:
                response_value[0] = 0xFF;
                response_length = 1;
                isNack=1;
                break;
        }
    } else if (msg -> action == CONFIGURE){
        switch (msg -> resource){
            case PIN0:
                configValue = bytes_to_uint32(msg->value, msg->value_lenght);
                gpio_set_direction(PIN0, configValue? GPIO_MODE_INPUT:GPIO_MODE_OUTPUT);
                pin0State = configValue? 1:0;
                response_value[0] = configValue;
                response_length = 1;
                break;
            case PIN1:
                configValue = bytes_to_uint32(msg->value, msg->value_lenght);
                gpio_set_direction(PIN1, configValue? GPIO_MODE_INPUT:GPIO_MODE_OUTPUT);
                pin1State = configValue? 1:0;
                response_value[0] = configValue;
                response_length = 1;
                break;
            case PIN2:
                configValue = bytes_to_uint32(msg->value, msg->value_lenght);
                gpio_set_direction(PIN2, configValue? GPIO_MODE_INPUT:GPIO_MODE_OUTPUT);
                pin2State = configValue? 1:0;
                response_value[0] = configValue;
                response_length = 1;
                break;
            case PIN3:
                configValue = bytes_to_uint32(msg->value, msg->value_lenght);
                gpio_set_direction(PIN3, configValue? GPIO_MODE_INPUT:GPIO_MODE_OUTPUT);
                pin3State = configValue? 1:0;
                response_value[0] = configValue;
                response_length = 1;
                break;
            case KEY:
                if (msg -> value_lenght > 5 && msg ->value_lenght <=21) {
                    for (int i=0; i<16; i++){
                        key[i] = msg ->value[i];
                    }
                    stored = 1;
                } else {
                    for (int j=0; j<4; j++){
                        if (j%4 == 0){
                            response_value[j] = key[j] ^ 0xA1;
                        } else if (j%4 == 1) {
                            response_value[j] = key[j] ^ 0x28;
                        } else if (j%2 == 2) {
                            response_value[j] = key[j] ^ 0x92;
                        } else if (j%3 == 3) {
                            response_value[j] = key[j] ^ 0x29;
                        }
                    }
                    response_length = 16;

                }
                break; 
            default:
                if (stored){
                    response_value[0] = 0;
                    response_length = 1;
                    stored = 0;
                } else {
                    response_value[0] = 0xFF;
                    response_length = 1;
                    isNack=1;
                }
                
                break;
        }
    } else {
        response_value[0] = 0xFF;
        response_length = 1;
        isNack=1;
    }

    return answer(response, response_value, response_length, isNack);
}

void tcp_client(void) {
    uint8_t rx_buffer[BUF_SIZE];
    int addr_family = AF_INET;
    int ip_protocol = IPPROTO_IP;

    load_timer_on(&timer_on_seconds);
    load_timer_off(&timer_off_seconds);

    int64_t last_keepalive = esp_timer_get_time();

    while (1) {
        bool has_internet = check_internet_connection();
        const char *target_ip = has_internet ? IP_PRIMARY : IP_FALLBACK;
        printf("Usando IP: %s\n", target_ip);

        struct sockaddr_in dest_addr;
        inet_pton(AF_INET, target_ip, &dest_addr.sin_addr);
        dest_addr.sin_family = AF_INET;
        dest_addr.sin_port = htons(PORT);

        int sock = socket(addr_family, SOCK_STREAM, ip_protocol);
        if (sock < 0) {
            printf("Error creando socket: errno %d\n", errno);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        printf("Conectando a %s:%d\n", target_ip, PORT);
        int err = connect(sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
        if (err != 0) {
            printf("Fallo conexión: errno %d\n", errno);
            close(sock);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        printf("Conectado correctamente\n");
        uint8_t login[8];
        login[0] = 0xCA; 
        login[1] = 0xFE; 
        login[2] = 0x05;  
                
        login[3] = 0x00;
        login[4] = 0x13;
        login[5] = 0xAC;
        login[6] = 0x0D;
                
        login[7] = (ACCESS << 4) | SERVER;
        send(sock, login, 8, 0);

        while (1) {

            int64_t now = esp_timer_get_time();
            
            if (restart == 1){
                nowR = esp_timer_get_time();
            }

            check_timer_schedule();

            if ((now - last_keepalive) > kaSeconds * 1000000) {
                uint8_t keepalive[8];
                keepalive[0] = 0xCA; 
                keepalive[1] = 0xFE; 
                keepalive[2] = 0x05;  
                
                keepalive[3] = 0x00;
                keepalive[4] = 0x13;
                keepalive[5] = 0xAC;
                keepalive[6] = 0x0D;
                
                keepalive[7] = 0x5F; 
                
                isKA = 1;
                send(sock, keepalive, 8, 0);
                printf("Keep-alive enviado\n");
                last_keepalive = now;
            }

            if (((nowR - restartTimer) > 5 * 1000000) && restart){
                esp_restart();
            } else if (!restart) {
                nowR = 0;
                restartTimer = 0;
            }


            int received = recv(sock, rx_buffer, sizeof(rx_buffer) - 1, MSG_DONTWAIT);
            if (received > 0) {
                printf("%d Bytes recibidos \n",received);
                Message msg;

                if (binnaryMessage(rx_buffer, received, &msg)){
                    uint8_t response[64];
                    size_t response_len = commands(&msg, response);
                    send(sock, response, response_len, 0);
                } else {
                    if (!isAck) printf("Error con el mensaje\n");
                }
            } else if (received == 0 && !isAck) {
                printf("Servidor cerró conexión\n");
                break;
            } 

            vTaskDelay(pdMS_TO_TICKS(10));
        }

        printf("Reintentando conexión...\n");
        shutdown(sock, 0);
        close(sock);
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
