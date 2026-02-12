#include "nvs_flash.h"
#include "esp_netif.h"
#include "protocol_examples_common.h"
#include "esp_event.h"


extern void tcp_client(void);
extern void gpio_init(void);
extern void pwm_init(void);
extern void load_timer_state(bool* state);
extern void init_sntp(const char* timezone);  
extern bool timerState;

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    printf("NVS Flash inicializado\n");
    
    ESP_ERROR_CHECK(esp_netif_init());
    printf("Netif inicializado\n");
    
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    printf("Event loop creado\n");
    
    load_timer_state(&timerState);
    printf("Estado inicial del temporizador: %d\n", timerState);
    
    ESP_ERROR_CHECK(example_connect());
    printf("Conectado a la red\n");

    init_sntp("PST8PDT");
    vTaskDelay(pdMS_TO_TICKS(5000));
    
    gpio_init();
    pwm_init();
    
    tcp_client();
}
