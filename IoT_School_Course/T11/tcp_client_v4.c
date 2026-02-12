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

#define IP_PRIMARY "172.20.10.2"//"148.231.130.229"   
#define IP_FALLBACK "172.20.10.2" 
#define PORT 50005
#define UART_PORT UART_NUM_0
#define BUF_SIZE 128

#define PWM_PIN        18
#define PWM_FREQUENCY  1000
#define PWM_RESOLUTION LEDC_TIMER_8_BIT
#define PWM_MAX_DUTY   255

#define PING_TIMEOUT_MS 5000
#define PING_TARGET "8.8.8.8"


char command[1024];
int percentage = 0;
bool timerState;
bool manual_override = false;
int32_t timer_on_seconds = -1;  
int32_t timer_off_seconds = -1;  

void gpio_init() {
    gpio_set_direction(2, GPIO_MODE_OUTPUT);
    gpio_pullup_en(2);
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

// ============= FUNCIONES NVS PARA TIMER =============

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

// ============= FUNCIONES DE TIEMPO =============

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


int commands(char *rxbuffer) {
    char *token = strtok(rxbuffer, ":");
    int f = 0;
    if (!strcmp(token, "UABC") || !strcmp(token, "uabc")) {
        token = strtok(NULL, ":");
        if (!strcmp(token, "a1289229") || !strcmp(token, "A1289229")) {
            token = strtok(NULL, ":");
            if (!strcmp(token, "R")) {
                f = 1;
            } else if (!strcmp(token, "W")) {
                f = 2;
            }

            if (f == 2) {
                token = strtok(NULL, ":");
                if (!strcmp(token, "L")) {
                    token = strtok(NULL, ":");
                    gpio_set_level(2, (!strcmp(token, "1")? 1:0));
                    manual_override = true;
                    timerState = false;
                    sprintf(command, "ACK:%d", gpio_get_level(2));
                    return 1;
                } else if (!strcmp(token, "W")) {
                    token = strtok(NULL, " ");
                    if (token != NULL) {
                        percentage = atoi(token);
                        int duty = (percentage * PWM_MAX_DUTY) / 100;
                        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
                        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
                        sprintf(command, "ACK:%d", percentage);
                        return 1;
                    }
                } else if (!strcmp(token, "H")) {
                    token = strtok(NULL, ":");
                    if (token != NULL) {
                        timerState = (!strcmp(token, "1"));
                        if (timerState) {
                            manual_override = true;
                        }
                        save_timer_state(timerState);
                        sprintf(command, "ACK:%d", timerState);
                        return 1;
                    }
                } else if (!strcmp(token, "N")) {
                    token = strtok(NULL, ":");
                    if (token != NULL) {
                        int32_t seconds = atoi(token);
                        if (seconds >= 0 && seconds < 86400) {  
                            timer_on_seconds = seconds;
                            if (save_timer_on(seconds) == ESP_OK) {
                                sprintf(command, "ACK:%" PRId32, seconds);
                            } else {
                                sprintf(command, "NACK");
                            }
                        } else {
                            printf("Error: segundos fuera de rango (0-86399)\n");
                            sprintf(command, "NACK");
                        }
                        return 1;
                    }
                } else if (!strcmp(token, "F")) {
                    token = strtok(NULL, ":");
                    if (token != NULL) {
                        int32_t seconds = atoi(token);
                        if (seconds >= 0 && seconds < 86400) {  
                            timer_off_seconds = seconds;
                            if (save_timer_off(seconds) == ESP_OK) {
                                sprintf(command, "ACK:%" PRId32, seconds);
                            } else {
                                sprintf(command, "NACK");
                            }
                        } else {
                            printf("Error: segundos fuera de rango (0-86399)\n");
                            sprintf(command, "NACK");
                        }
                        return 1;
                    }
                }
            } else if (f == 1) {
                token = strtok(NULL, ":");
                if (!strcmp(token, "L")) {
                    sprintf(command, "ACK:%d", gpio_get_level(2));
                    return 1;
                } else if (!strcmp(token, "A")) {
                    sprintf(command, "ACK:%d", adc1_get_raw(ADC1_CHANNEL_0));
                    return 1;
                } else if (!strcmp(token, "P")) {
                    sprintf(command, "ACK:%d", percentage);
                    return 1;
                } else if (!strcmp(token, "H")) {
                    sprintf(command, "ACK:%d", timerState);
                    return 1;
                } else if (!strcmp(token, "N")) {
                    if (timer_on_seconds >= 0) {
                        sprintf(command, "ACK:%" PRId32, timer_on_seconds);
                    } else {
                        sprintf(command, "ACK:-1");
                    }
                    return 1;
                } else if (!strcmp(token, "F")) {
                    if (timer_off_seconds >= 0) {
                        sprintf(command, "ACK:%" PRId32, timer_off_seconds);
                    } else {
                        sprintf(command, "ACK:-1");
                    }
                    return 1;
                }
            }
        }
    }
    return 0;
}

void tcp_client(void) {
    char rx_buffer[BUF_SIZE];
    char tx_buffer[BUF_SIZE];
    int addr_family = AF_INET;
    int ip_protocol = IPPROTO_IP;

    load_timer_on(&timer_on_seconds);
    load_timer_off(&timer_off_seconds);

    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
    };
    uart_param_config(UART_PORT, &uart_config);
    uart_driver_install(UART_PORT, BUF_SIZE * 2, 0, 0, NULL, 0);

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
        send(sock, "UABC:a1289229:L:S:Login", strlen("UABC:a1289229:L:S:Login"), 0);

        while (1) {
            int len = uart_read_bytes(UART_PORT, (uint8_t *)tx_buffer, BUF_SIZE - 1, pdMS_TO_TICKS(1000));
            int64_t now = esp_timer_get_time();

            check_timer_schedule();

            if ((now - last_keepalive) > 9 * 1000000) {
                send(sock, "UABC:a1289229:K:S:Keep-Alive", strlen("UABC:a1289229:K:S:Keep-Alive"), 0);
                last_keepalive = now;
            }

            if (len > 0) {
                tx_buffer[len] = 0;
                send(sock, tx_buffer, len, 0);
            }

            int received = recv(sock, rx_buffer, sizeof(rx_buffer) - 1, MSG_DONTWAIT);
            if (received > 0) {
                rx_buffer[received] = 0;
                if (strcmp(rx_buffer, "ACK\r") && strcmp(rx_buffer, "NACK\r")) {
                    if (commands(rx_buffer))
                        send(sock, command, strlen(command), 0);
                    else
                        send(sock, "NACK", strlen("NACK"), 0);
                }
                uart_write_bytes(UART_PORT, "Server: ", 8);
                uart_write_bytes(UART_PORT, rx_buffer, received);
                uart_write_bytes(UART_PORT, "\n", 1);
            } else if (received == 0) {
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
