#include "radio_tasks.h"

static const uint8_t radio_addr = 0x64 << 1;
static const uint8_t lcd_addr = 0x27 << 1;
static rx_mode_t rx_mode = FM_MODE;
static uint16_t input_freq = 0;
static uint16_t fm_freq = 9100;
static uint16_t am_freq = 610;
static uint8_t is_mono = 1;
static uint8_t scan_is_mw = 1;
static uint16_t scan_fm_freq_list[211];
static uint8_t scan_fm_mem_idx = 0;
static uint8_t scan_fm_stations_found = 0;
static uint16_t scan_lw_freq_list[17];
static uint8_t scan_lw_mem_idx = 0;
static uint8_t scan_lw_stations_found = 0;
static uint16_t scan_mw_freq_list[133];
static uint8_t scan_mw_mem_idx = 0;
static uint8_t scan_mw_stations_found = 0;
static char scan_interrupted_key = '\0';
static uint8_t backlight_status = 1;

typedef enum state_t {
    DISPLAY_MODE,
    INPUT_MODE,
    SCAN_MODE
} state_t;

static state_t current_state = DISPLAY_MODE;

typedef struct scan_config_t {
    uint16_t min_freq;
    uint16_t max_freq;
    uint16_t step;
    uint8_t num_of_channels;
    int16_t rssi_threshold;
    uint16_t usn_threshold;     // Noise in AM mode
    uint16_t wam_threshold;     // Co-channel in AM mode, either 0 or 1
    int16_t offset_threshold;
} scan_config_t;

static scan_config_t scan_config_fm = {
    .min_freq = 8700,
    .max_freq = 10800,
    .step = 10,             // 211 channels
    .num_of_channels = 211,
    .rssi_threshold = 25,   // dBuV
    .usn_threshold = 27,    // %
    .wam_threshold = 23,    // %
    .offset_threshold = 10  // kHz
};

static scan_config_t scan_config_lw = {
    .min_freq = 144,
    .max_freq = 288,
    .step = 9,              // 17 channels
    .num_of_channels = 17,
    .rssi_threshold = 35,   // dBuV
    .usn_threshold = 100,   // %
    .wam_threshold = 2,     // No co-channel rejection
    .offset_threshold = 10  // kHz
};

static scan_config_t scan_config_mw = {
    .min_freq = 522,
    .max_freq = 1710,
    .step = 9,              // 133 channels
    .num_of_channels = 133,
    .rssi_threshold = 30,   // dBuV
    .usn_threshold = 100,   // %
    .wam_threshold = 2,     // No co-channel rejection
    .offset_threshold = 10  // kHz
};

QueueHandle_t keypad_queue = NULL;

static void fm_radio_display_update(void) {
    char buffer[17];
    lcd_goto(0, 0);
    int len = sprintf(buffer, "%u.%u MHz", fm_freq / 100, fm_freq % 100);
    while(len < 16) {
        buffer[len] = ' ';
        len = len + 1;
    }
    buffer[16] = '\0';
    lcd_print(buffer);
    lcd_goto(0, 1);
    lcd_print("FM MODE  ");
    lcd_goto(9, 1);
    if(is_mono) {
        lcd_print("MONO   ");
    }
    else {
        lcd_print("STEREO ");
    }
}

static void am_radio_display_update(void) {
    char buffer[17];
    lcd_goto(0, 0);
    int len = sprintf(buffer, "%u kHz", am_freq);
    while(len < 16) {
        buffer[len] = ' ';
        len = len + 1;
    }
    buffer[16] = '\0';
    lcd_print(buffer);
    lcd_goto(0, 1);
    lcd_print("AM MODE         ");
}

static void scan_mode_display_update(void) {
    char buffer[17];
    lcd_goto(0, 0);
    int len = 0;
    if(
        (rx_mode == FM_MODE && scan_fm_stations_found == 0) ||
        (rx_mode == AM_MODE && scan_lw_stations_found == 0 && !scan_is_mw) ||
        (rx_mode == AM_MODE && scan_mw_stations_found == 0 && scan_is_mw)
    ) {
        lcd_print("IDX 0/0         ");
    }
    else {
        if(rx_mode == FM_MODE) {
            len = sprintf(buffer, "IDX %u/%u", scan_fm_mem_idx + 1, scan_fm_stations_found);
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                len = sprintf(buffer, "IDX %u/%u", scan_lw_mem_idx + 1, scan_lw_stations_found);
            }
            else {
                len = sprintf(buffer, "IDX %u/%u", scan_mw_mem_idx + 1, scan_mw_stations_found);
            }
        }
        while(len < 16) {
            buffer[len] = ' ';
            len = len + 1;
        }
        buffer[16] = '\0';
        lcd_print(buffer);
    }
    uint16_t mem_freq = 0; 
    if(rx_mode == FM_MODE) {
        mem_freq = scan_fm_freq_list[scan_fm_mem_idx];
    }
    else if(rx_mode == AM_MODE) {
        if(!scan_is_mw) {
            mem_freq = scan_lw_freq_list[scan_lw_mem_idx];
        }
        else {
            mem_freq = scan_mw_freq_list[scan_mw_mem_idx];
        }
    }
    lcd_goto(0, 1);
    if(mem_freq == 0) {
        lcd_print("EMPTY           ");
    }
    else {
        if(rx_mode == FM_MODE) {
            len = sprintf(buffer, "%u.%u MHz", mem_freq / 100, mem_freq % 100);
        }
        else if(rx_mode == AM_MODE) {
            len = sprintf(buffer, "%u kHz", mem_freq);
        }
        while(len < 16) {
            buffer[len] = ' ';
            len = len + 1;
        }
        buffer[16] = '\0';
        lcd_print(buffer);
    }
}

static uint8_t is_in_fm_range(const uint16_t freq) {
    return (6500 <= freq && freq <= 10800);
}

static uint8_t is_in_lw_range(const uint16_t freq) {
    return (144 <= freq && freq <= 288);
}

static uint8_t is_in_mw_range(const uint16_t freq) {
    return (522 <= freq && freq <= 1710);
}

static uint8_t is_in_sw_range(const uint16_t freq) {
    return (2300 <= freq && freq <= 27000);
}

static uint8_t is_in_am_range(const uint16_t freq) {
    return is_in_lw_range(freq) || is_in_mw_range(freq) || is_in_sw_range(freq);
}

static void radio_scan(const scan_config_t *scan_config) {
    if(rx_mode == FM_MODE) {
        scan_fm_mem_idx = 0;
        scan_fm_stations_found = 0;
    }
    else if(rx_mode == AM_MODE) {
        if(!scan_is_mw) {
            scan_lw_mem_idx = 0;
            scan_lw_stations_found = 0;
        }
        else {
            scan_mw_mem_idx = 0;
            scan_mw_stations_found = 0;
        }
    }
    for(uint8_t i = 0; i < scan_config->num_of_channels; i = i + 1) {
        if(rx_mode == FM_MODE) {
            scan_fm_freq_list[i] = 0;
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                scan_lw_freq_list[i] = 0;
            }
            else {
                scan_mw_freq_list[i] = 0;
            }
        }
    }
    for(uint16_t scan_freq = scan_config->min_freq; scan_freq <= scan_config->max_freq; scan_freq += scan_config->step) {
        tef6686_set_freq(scan_freq);
        vTaskDelay(pdMS_TO_TICKS(50));
        int16_t rssi;
        uint16_t usn;
        uint16_t wam;
        int16_t offset;
        tef6686_get_signal_quality(&rssi, &usn, &wam, &offset);
        if(
            rssi >= scan_config->rssi_threshold &&
            usn < scan_config->usn_threshold &&
            wam < scan_config->wam_threshold &&
            offset < scan_config->offset_threshold
        ) {
            if(rx_mode == FM_MODE) {
                scan_fm_freq_list[scan_fm_mem_idx] = scan_freq;
                scan_fm_stations_found += 1;
                scan_fm_mem_idx += 1;
            }
            else if(rx_mode == AM_MODE) {
                if(!scan_is_mw) {
                    scan_lw_freq_list[scan_lw_mem_idx] = scan_freq;
                    scan_lw_stations_found += 1;
                    scan_lw_mem_idx += 1;
                }
                else {
                    scan_mw_freq_list[scan_mw_mem_idx] = scan_freq;
                    scan_mw_stations_found += 1;
                    scan_mw_mem_idx += 1;
                }
            }
        }
        if(xQueueReceive(keypad_queue, &scan_interrupted_key, 0) == pdPASS) {
            return;
        }
    }
}

static uint8_t handle_global_event(const char key) {
    // For global event that process key without caring about current mode
    if(key == '#') {
        backlight_status = !backlight_status;
        lcd_set_backlight(backlight_status);
        return 1;
    }
    return 0;
}

static void display_mode(const char key) {
    if(key >= '0' && key <= '9') {
        lcd_goto(0, 0);
        lcd_print_char(key);
        lcd_goto(1, 0);
        lcd_print("               ");
        lcd_goto(0, 1);
        lcd_print("                ");
        lcd_goto(1, 0); // Return to 1, 0 after screen clear
        input_freq = (uint16_t )key - '0';
        current_state = INPUT_MODE;
    }
    else if(key == '*') {
        lcd_goto(0, 0);
        if(rx_mode == FM_MODE) {
            lcd_print("FM Scan!        ");
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                lcd_print("LW Scan!        ");
            }
            else {
                lcd_print("MW Scan!        ");
            }
        }
        lcd_goto(0, 1);
        lcd_print("                ");
        vTaskDelay(pdMS_TO_TICKS(500));
        scan_mode_display_update();
        current_state = SCAN_MODE;
    }
    else if(key == 'A') {
        if(rx_mode == FM_MODE) {
            tef6686_set_mode(AM_MODE);
            tef6686_set_freq(am_freq);
            tef6686_set_softmute(0, 0);
            rx_mode = AM_MODE;
            am_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            tef6686_set_mode(FM_MODE);
            tef6686_set_freq(fm_freq);
            rx_mode = FM_MODE;
            fm_radio_display_update();
        }
    }
    else if(key == 'B') {
        if(rx_mode == FM_MODE) {
            if(is_mono) {
                tef6686_set_stereo();
                is_mono = 0;
            }
            else {
                tef6686_set_mono();
                is_mono = 1;
            }
            fm_radio_display_update();
        }
    }
    else if(key == 'C') {
        // Increment frequency
        if(rx_mode == FM_MODE) {
            if(fm_freq == 10800) {
                fm_freq = 6500;
            }
            else {
                fm_freq += 10;  // One press increase the frequency by 100 kHz
            }
            tef6686_set_freq(fm_freq);
            fm_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            if(am_freq == 288) {
                am_freq = 144;
            }
            else if(am_freq == 1710) {
                am_freq = 522;
            }
            else if(am_freq == 27000) {
                am_freq = 2300;
            }
            else {
                am_freq += 1;   // One press increase the frequency by 1 kHz
            }
            tef6686_set_freq(am_freq);
            am_radio_display_update();
        }
    }
    else if(key == 'D') {
        // Decrement frequency
        if(rx_mode == FM_MODE) {
            if(fm_freq == 6500) {
                fm_freq = 10800;   
            }
            else {
                fm_freq -= 10;  // One press increase the frequency by 100 kHz
            }
            tef6686_set_freq(fm_freq);
            fm_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            if(am_freq == 144) {
                am_freq = 288;
            }
            else if(am_freq == 522) {
                am_freq = 1710;
            }
            else if(am_freq == 2300) {
                am_freq = 27000;
            }
            else {
                am_freq -= 1;   // One press increase the frequency by 1 kHz
            }
            tef6686_set_freq(am_freq);
            am_radio_display_update();
        }
    }
}

static void input_mode(const char key) {
    uint16_t freq = 0;
    if(key >= '0' && key <= '9') {
        lcd_print_char(key);
        uint16_t temp = (uint16_t )key - '0';
        input_freq = input_freq * 10 + temp;
    }
    else if(key == 'A') {
        if(rx_mode == FM_MODE) {
            freq = input_freq * 10;
        }
        else if(rx_mode == AM_MODE) {
            freq = input_freq;
        }
        if(rx_mode == FM_MODE && !is_in_fm_range(freq)) {
            freq = fm_freq;
        }
        else if(rx_mode == AM_MODE && !is_in_am_range(freq)) {
            freq = am_freq;
        }
        if(rx_mode == FM_MODE) {
            fm_freq = freq;
        }
        else if(rx_mode == AM_MODE) {
            am_freq = freq;
        }
        tef6686_set_freq(freq);
        input_freq = 0;
        current_state = DISPLAY_MODE;
        if(rx_mode == FM_MODE) {
            fm_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            am_radio_display_update();
        }
    }
}

static void scan_mode(const char key) {
    if(key == 'C') {        //      Next memory location
        if(rx_mode == FM_MODE) {
            if(scan_fm_stations_found > 0) {
                if(scan_fm_mem_idx + 1 < scan_fm_stations_found) {
                    scan_fm_mem_idx += 1;
                }
                else {
                    scan_fm_mem_idx = 0;
                }
                tef6686_set_freq(scan_fm_freq_list[scan_fm_mem_idx]);
            }
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                if(scan_lw_stations_found > 0) {
                    if(scan_lw_mem_idx + 1 < scan_lw_stations_found) {
                        scan_lw_mem_idx += 1;
                    }
                    else {
                        scan_lw_mem_idx = 0;
                    }
                    tef6686_set_freq(scan_lw_freq_list[scan_lw_mem_idx]);
                }
            }
            else {
                if(scan_mw_stations_found > 0) {
                    if(scan_mw_mem_idx + 1 < scan_mw_stations_found) {
                        scan_mw_mem_idx += 1;
                    }
                    else {
                        scan_mw_mem_idx = 0;
                    }
                    tef6686_set_freq(scan_mw_freq_list[scan_mw_mem_idx]);
                }
            }
        }
        scan_mode_display_update();
    }
    else if(key == 'D') {   //      Previous memory location
        if(rx_mode == FM_MODE) {
            if(scan_fm_stations_found > 0) {
                if(scan_fm_mem_idx > 0) {
                    scan_fm_mem_idx -= 1;
                }
                else {
                    scan_fm_mem_idx = scan_fm_stations_found - 1;
                }
                tef6686_set_freq(scan_fm_freq_list[scan_fm_mem_idx]);
            }
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                if(scan_lw_stations_found > 0) {
                    if(scan_lw_mem_idx > 0) {
                        scan_lw_mem_idx -= 1;
                    }
                    else {
                        scan_lw_mem_idx = scan_lw_stations_found - 1;
                    }
                    tef6686_set_freq(scan_lw_freq_list[scan_lw_mem_idx]);
                }
            }
            else {
                if(scan_mw_stations_found > 0) {
                    if(scan_mw_mem_idx > 0) {
                        scan_mw_mem_idx -= 1;
                    }
                    else {
                        scan_mw_mem_idx = scan_mw_stations_found - 1;
                    }
                    tef6686_set_freq(scan_mw_freq_list[scan_mw_mem_idx]);
                }
            }
        }
        scan_mode_display_update();
    }
    else if(key == 'A') {   //      Start scan
        lcd_goto(0, 0);
        lcd_print("Scanning...     ");
        lcd_goto(0, 1);
        lcd_print("                ");
        if(rx_mode == FM_MODE) {
            radio_scan(&scan_config_fm);
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                radio_scan(&scan_config_lw);
            }
            else {
                radio_scan(&scan_config_mw);
            }
        }
        lcd_goto(0, 0);
        lcd_print("Scan finished   ");
        lcd_goto(0, 1);
        lcd_print("                ");
        vTaskDelay(pdMS_TO_TICKS(500));
        if(rx_mode == FM_MODE) {
            scan_fm_mem_idx = 0;
            if(scan_fm_freq_list[0] != 0) {
                fm_freq = scan_fm_freq_list[scan_fm_mem_idx];
                tef6686_set_freq(fm_freq);
            }
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                scan_lw_mem_idx = 0;
                if(scan_lw_freq_list[0] != 0) {
                    am_freq = scan_lw_freq_list[scan_lw_mem_idx];
                }
            }
            else {
                scan_mw_mem_idx = 0;
                if(scan_mw_freq_list[0] != 0) {
                    am_freq = scan_mw_freq_list[scan_mw_mem_idx];
                }
            }
            tef6686_set_freq(am_freq);
        }
        scan_mode_display_update();
        if(scan_interrupted_key != '\0') {
            // Prevent another process/function when using A, B, C, D, * button
            scan_interrupted_key = '\0';
        }
    }
    else if(key == 'B') {   //      Set current freq in memory to DISPLAY_MODE
        if(rx_mode == FM_MODE) {
            if(scan_fm_stations_found > 0) {
                fm_freq = scan_fm_freq_list[scan_fm_mem_idx];
            }
            tef6686_set_freq(fm_freq);
            fm_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            if(!scan_is_mw) {
                if(scan_lw_stations_found > 0) {
                    am_freq = scan_lw_freq_list[scan_lw_mem_idx];
                }
            }
            else {
                if(scan_mw_stations_found > 0) {
                    am_freq = scan_mw_freq_list[scan_mw_mem_idx];
                }
            }
            tef6686_set_freq(am_freq);
            am_radio_display_update();
        }
        current_state = DISPLAY_MODE;
    }
    else if(key == '0') {   //      In AM mode, this will toggle between MW or LW scan
        if(rx_mode == AM_MODE) {
            // The sequence is Start -> A (Enter AM) -> * -> 0 -> * -> * -> LW scan
            scan_is_mw = !scan_is_mw;
        }
    }
    else if(key == '*') {   //      Exit scan mode
        if(rx_mode == FM_MODE) {
            tef6686_set_freq(fm_freq);
            fm_radio_display_update();
        }
        else if(rx_mode == AM_MODE) {
            tef6686_set_freq(am_freq);
            am_radio_display_update();
        }
        current_state = DISPLAY_MODE;
    }
}

void tasks_init(I2C_HandleTypeDef *radio_I2Cx, I2C_HandleTypeDef *lcd_I2Cx, GPIO_TypeDef **ports, uint16_t *pins) {
    keypad_queue = xQueueCreate(10, sizeof(char));
    keypad_init(ports, pins);
    tef6686_init(radio_I2Cx, radio_addr);
    tef6686_set_mode(FM_MODE);
    tef6686_set_fm_deemphasis(FM_DEEMPHASIS_50);
    tef6686_set_freq(fm_freq);
    tef6686_set_mute(0);
    tef6686_set_mono();
    is_mono = 1;
    for(uint8_t i = 0; i < scan_config_fm.num_of_channels; i = i + 1) {
        scan_fm_freq_list[i] = 0;
    }
    for(uint8_t i = 0; i < scan_config_lw.num_of_channels; i = i + 1) {
        scan_lw_freq_list[i] = 0;
    }
    for(uint8_t i = 0; i < scan_config_mw.num_of_channels; i = i + 1) {
        scan_mw_freq_list[i] = 0;
    }
    HAL_Delay(43);
    rx_mode = FM_MODE;
    current_state = DISPLAY_MODE;
    lcd_init(lcd_I2Cx, lcd_addr);
}

void keypad_task(void *pvParameters) {
    TickType_t last_wake_time = xTaskGetTickCount();
    char raw_key = '\0';
    char candidate_key = '\0';
    char stable_key = '\0';
    uint8_t debounce_count = 0;
    while(1) {
        raw_key = keypad_get();
        if(raw_key == candidate_key) {
            if(debounce_count < 4) {
                debounce_count += 1;
            }
        }
        else {
            candidate_key = raw_key;
            debounce_count = 1;
        }
        if(debounce_count >= 4 && candidate_key != stable_key) {
            stable_key = candidate_key;
            if(stable_key != '\0') {
                xQueueSend(keypad_queue, &stable_key, 0);
            }
        }
        vTaskDelayUntil(&last_wake_time, pdMS_TO_TICKS(10));        
    }
}

void fsm_task(void *pvParameters) {
    fm_radio_display_update();
    char key = '\0';
    while(1) {
        if(xQueueReceive(keypad_queue, &key, 0) == pdPASS) {
            if(!handle_global_event(key)) {
                switch(current_state) {
                    case DISPLAY_MODE:
                        display_mode(key);
                        break;
                    case INPUT_MODE:
                        input_mode(key);
                        break;
                    case SCAN_MODE:
                        scan_mode(key);
                        break;
                    default:
                        break;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
