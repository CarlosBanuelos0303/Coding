
#include <string.h>
#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "protocol_examples_common.h"
#include "esp_timer.h"

#include "lwip/err.h"
#include "lwip/sockets.h"
#include "lwip/sys.h"
#include <lwip/netdb.h>

#define TCP_PORT                    50005
#define UDP_PORT                    50006
#define KEEPALIVE_IDLE              5
#define KEEPALIVE_INTERVAL          5
#define KEEPALIVE_COUNT             3
#define SESSION_TIMEOUT_US          10000000  
#define UDP_QUEUE_SIZE              10

static const char *TAG = "server";

typedef struct {
    char data[128];
    int len;
} udp_message_t;

typedef struct {
    bool logged_in;
    int64_t last_keepalive;
    char client_id[64];
    int tcp_sock;
} session_t;


static QueueHandle_t udp_queue = NULL;
static session_t* active_session = NULL;

bool verify_login(const char* buffer, session_t* session) {
    if (strncmp(buffer, "UABC:", 5) != 0) {
        return false;
    }
    
    char buffer_copy[128];
    strncpy(buffer_copy, buffer, sizeof(buffer_copy) - 1);
    buffer_copy[sizeof(buffer_copy) - 1] = 0;
    
    char* token = strtok(buffer_copy, ":");
    if (!token || (strcmp(token, "UABC") != 0 && strcmp(token, "uabc") != 0)) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || (strcmp(token, "a1289229") != 0 && strcmp(token, "A1289229") != 0)) {
        return false;
    }
    
    strncpy(session->client_id, "a1289229", sizeof(session->client_id) - 1);
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "L") != 0) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "S") != 0) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "Login") != 0) {
        return false;
    }
    
    return true;
}


bool verify_keepalive(const char* buffer) {

    if (strncmp(buffer, "UABC:", 5) != 0) {
        return false;
    }
    
    char buffer_copy[128];
    strncpy(buffer_copy, buffer, sizeof(buffer_copy) - 1);
    buffer_copy[sizeof(buffer_copy) - 1] = 0;
    
    char* token = strtok(buffer_copy, ":");
    if (!token || (strcmp(token, "UABC") != 0 && strcmp(token, "uabc") != 0)) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || (strcmp(token, "a1289229") != 0 && strcmp(token, "A1289229") != 0)) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "K") != 0) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "S") != 0) {
        return false;
    }
    
    token = strtok(NULL, ":");
    if (!token || strcmp(token, "Keep-Alive") != 0) {
        return false;
    }
    
    return true;
}


void process_command(const char* rx_buffer, char* response, size_t response_size) {

    snprintf(response, response_size, "ACK\r");
}

static void udp_server_task(void *pvParameters)
{
    char rx_buffer[128];
    char addr_str[128];
    int addr_family = AF_INET;
    int ip_protocol = IPPROTO_IP;
    struct sockaddr_in dest_addr;

    dest_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(UDP_PORT);

    int sock = socket(addr_family, SOCK_DGRAM, ip_protocol);
    if (sock < 0) {
        ESP_LOGE(TAG, "No se pudo crear socket UDP: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }

    int err = bind(sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
    if (err < 0) {
        ESP_LOGE(TAG, "No se pudo hacer bind al socket UDP: errno %d", errno);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Servidor UDP escuchando en puerto %d", UDP_PORT);

    while (1) {
        struct sockaddr_storage source_addr;
        socklen_t socklen = sizeof(source_addr);
        
        int len = recvfrom(sock, rx_buffer, sizeof(rx_buffer) - 1, 0, 
                          (struct sockaddr *)&source_addr, &socklen);

        if (len < 0) {
            ESP_LOGE(TAG, "Error en recvfrom UDP: errno %d", errno);
            break;
        } else {
            rx_buffer[len] = 0;
            
            if (source_addr.ss_family == PF_INET) {
                inet_ntoa_r(((struct sockaddr_in *)&source_addr)->sin_addr, 
                           addr_str, sizeof(addr_str) - 1);
            }
            
            ESP_LOGI(TAG, "UDP recibido de %s: %s (%d bytes)", addr_str, rx_buffer, len);

            if (active_session != NULL && active_session->logged_in) {
                int sent = send(active_session->tcp_sock, rx_buffer, len, 0);
                if (sent < 0) {
                    ESP_LOGE(TAG, "Error al enviar mensaje UDP->TCP: errno %d", errno);
                } else {
                    ESP_LOGI(TAG, "Mensaje reenviado por TCP al cliente (ID: %s)", 
                            active_session->client_id);
                }
            } else {
                ESP_LOGW(TAG, "No hay sesión TCP activa. Mensaje UDP descartado.");
            }
        }
    }

    close(sock);
    vTaskDelete(NULL);
}

static void handle_client(const int sock, const char* addr_str)
{
    int len;
    char rx_buffer[128];
    char tx_buffer[128];
    session_t session = {
        .logged_in = false,
        .last_keepalive = 0,
        .client_id = {0},
        .tcp_sock = sock
    };

    ESP_LOGI(TAG, "Esperando login del cliente %s", addr_str);

    int flags = fcntl(sock, F_GETFL, 0);
    
    while (1) {
        if (session.logged_in) {
            int64_t now = esp_timer_get_time();
            if ((now - session.last_keepalive) > SESSION_TIMEOUT_US) {
                ESP_LOGW(TAG, "Sesión expirada para cliente %s (ID: %s). No se recibió keep-alive.", 
                         addr_str, session.client_id);
                break;
            }
        }

        len = recv(sock, rx_buffer, sizeof(rx_buffer) - 1, 0);
        
        if (len < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            ESP_LOGE(TAG, "Error durante recepción: errno %d", errno);
            break;
        } else if (len == 0) {
            ESP_LOGW(TAG, "Conexión cerrada por el cliente %s", addr_str);
            break;
        }

        rx_buffer[len] = 0; 
        ESP_LOGI(TAG, "TCP Recibido %d bytes: %s", len, rx_buffer);


        if (!session.logged_in) {
            if (verify_login(rx_buffer, &session)) {
                session.logged_in = true;
                session.last_keepalive = esp_timer_get_time();
                

                active_session = &session;
                
                ESP_LOGI(TAG, "Cliente %s (ID: %s) logueado exitosamente", addr_str, session.client_id);
                ESP_LOGI(TAG, "Sesión TCP activa establecida. Mensajes UDP serán reenviados.");
                

                snprintf(tx_buffer, sizeof(tx_buffer), "ACK\r");
                send(sock, tx_buffer, strlen(tx_buffer), 0);
                
                fcntl(sock, F_SETFL, flags | O_NONBLOCK);
            } else {
                ESP_LOGW(TAG, "Intento de login fallido desde %s", addr_str);
                snprintf(tx_buffer, sizeof(tx_buffer), "NACK\r");
                send(sock, tx_buffer, strlen(tx_buffer), 0);
                break;
            }
        }
        else {
            if (verify_keepalive(rx_buffer)) {
                session.last_keepalive = esp_timer_get_time();
                ESP_LOGI(TAG, "Keep-Alive recibido de %s (ID: %s)", addr_str, session.client_id);
                

                snprintf(tx_buffer, sizeof(tx_buffer), "ACK\r");
                send(sock, tx_buffer, strlen(tx_buffer), 0);
            } else {

                ESP_LOGI(TAG, "Procesando comando de %s: %s", addr_str, rx_buffer);
                process_command(rx_buffer, tx_buffer, sizeof(tx_buffer));
                
                int to_write = strlen(tx_buffer);
                while (to_write > 0) {
                    int written = send(sock, tx_buffer + (strlen(tx_buffer) - to_write), to_write, 0);
                    if (written < 0) {
                        ESP_LOGE(TAG, "Error durante envío: errno %d", errno);
                        return;
                    }
                    to_write -= written;
                }
            }
        }
    }

    if (active_session == &session) {
        active_session = NULL;
        ESP_LOGI(TAG, "Sesión TCP activa eliminada.");
    }

    if (session.logged_in) {
        ESP_LOGI(TAG, "Cerrando sesión del cliente %s (ID: %s)", addr_str, session.client_id);
    }
}

static void tcp_server_task(void *pvParameters)
{
    char addr_str[128];
    int addr_family = (int)pvParameters;
    int ip_protocol = 0;
    int keepAlive = 1;
    int keepIdle = KEEPALIVE_IDLE;
    int keepInterval = KEEPALIVE_INTERVAL;
    int keepCount = KEEPALIVE_COUNT;
    struct sockaddr_storage dest_addr;

    if (addr_family == AF_INET) {
        struct sockaddr_in *dest_addr_ip4 = (struct sockaddr_in *)&dest_addr;
        dest_addr_ip4->sin_addr.s_addr = htonl(INADDR_ANY);
        dest_addr_ip4->sin_family = AF_INET;
        dest_addr_ip4->sin_port = htons(TCP_PORT);
        ip_protocol = IPPROTO_IP;
    }

    int listen_sock = socket(addr_family, SOCK_STREAM, ip_protocol);
    if (listen_sock < 0) {
        ESP_LOGE(TAG, "No se pudo crear socket TCP: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }
    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    ESP_LOGI(TAG, "Socket TCP creado");

    int err = bind(listen_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr));
    if (err != 0) {
        ESP_LOGE(TAG, "No se pudo hacer bind al socket TCP: errno %d", errno);
        ESP_LOGE(TAG, "IPPROTO: %d", addr_family);
        goto CLEAN_UP;
    }
    ESP_LOGI(TAG, "Socket TCP enlazado, puerto %d", TCP_PORT);

    err = listen(listen_sock, 1);
    if (err != 0) {
        ESP_LOGE(TAG, "Error durante listen TCP: errno %d", errno);
        goto CLEAN_UP;
    }

    while (1) {
        ESP_LOGI(TAG, "Servidor TCP escuchando conexiones...");

        struct sockaddr_storage source_addr;
        socklen_t addr_len = sizeof(source_addr);
        int sock = accept(listen_sock, (struct sockaddr *)&source_addr, &addr_len);
        if (sock < 0) {
            ESP_LOGE(TAG, "No se pudo aceptar conexión TCP: errno %d", errno);
            break;
        }

        setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &keepAlive, sizeof(int));
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &keepIdle, sizeof(int));
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &keepInterval, sizeof(int));
        setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &keepCount, sizeof(int));
        
        if (source_addr.ss_family == PF_INET) {
            inet_ntoa_r(((struct sockaddr_in *)&source_addr)->sin_addr, addr_str, sizeof(addr_str) - 1);
        }
        ESP_LOGI(TAG, "Socket TCP aceptado, dirección IP: %s", addr_str);

        handle_client(sock, addr_str);

        shutdown(sock, 0);
        close(sock);
        ESP_LOGI(TAG, "Conexión TCP cerrada con %s", addr_str);
    }

CLEAN_UP:
    close(listen_sock);
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    ESP_ERROR_CHECK(example_connect());

    udp_queue = xQueueCreate(UDP_QUEUE_SIZE, sizeof(udp_message_t));
    if (udp_queue == NULL) {
        ESP_LOGE(TAG, "No se pudo crear la cola UDP");
        return;
    }

    xTaskCreate(udp_server_task, "udp_server", 4096, NULL, 5, NULL);
    xTaskCreate(tcp_server_task, "tcp_server", 4096, (void*)AF_INET, 5, NULL);
    
    ESP_LOGI(TAG, "Servidores TCP (puerto %d) y UDP (puerto %d) iniciados", TCP_PORT, UDP_PORT);
}
