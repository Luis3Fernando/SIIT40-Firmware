#include <esp_now.h>
#include <WiFi.h>
#include "DHT.h"

// --- CONFIGURACION DE HARDWARE ---
#define PIN_DHT 14
#define PIN_DHT_CONTROL 13  // Pin para la Base del 2N2222A (Con tu R 3.3k)
#define PIN_LDR 39
#define PIN_CO2 36
#define DHTTYPE DHT22

DHT dht(PIN_DHT, DHTTYPE);

// --- ESTRUCTURAS DE DATOS ---
// Debe ser EXACTAMENTE igual a la del Nodo A
typedef struct struct_telemetria {
    char nodo_id[2];  
    char tipo_registro[12];   
    float temp_c;
    float hum_pct;
    float hum_suelo_pct;
    int co2_ppm;
    float ph;    
    int luz_lux;
    int ventilacion_pos; 
    float voltaje_local;
} struct_telemetria;

struct_telemetria misDatos;

// MAC del Gateway (Padre)
uint8_t broadcastAddress[] = {0xCC, 0x7B, 0x5C, 0xA8, 0x24, 0x1C};

// ==========================================
// BLOQUE: SENSORES (SENSING)
// ==========================================

void resetDHT() {
    Serial.println("\n[!] [NODO B] DHT22 bloqueado. Reiniciando sensor...");
    digitalWrite(PIN_DHT_CONTROL, LOW); // Corta GND a través del transistor
    delay(2000);
    digitalWrite(PIN_DHT_CONTROL, HIGH); // Activa GND
    delay(2500);
    dht.begin();
    Serial.println("[OK] [NODO B] Sensor restablecido.");
}

void leerTemperaturaHumedad() {
    float h = dht.readHumidity();
    float t = dht.readTemperature();
    if (isnan(h) || isnan(t) || t < -10.0) {
        misDatos.temp_c = -99.0; misDatos.hum_pct = -99.0;
        resetDHT(); 
    } else {
        misDatos.temp_c = t; misDatos.hum_pct = h;
    }
}

void leerCO2() {
    int valorADC = analogRead(PIN_CO2);
    misDatos.co2_ppm = map(valorADC, 0, 4095, 400, 3000);
}

void leerLuz() {
    int lecturaRaw = analogRead(PIN_LDR);
    misDatos.luz_lux = map(lecturaRaw, 4095, 0, 0, 1000);
    misDatos.luz_lux = constrain(misDatos.luz_lux, 0, 1000); 
}

void leerHumedadSuelo() {
    int pines[] = {32, 33, 34};
    long sumaTotalRaw = 0;
    int sensoresActivos = 0;

    Serial.println("\n--- [NODO B] Lectura Suelo ---");
    for (int i = 0; i < 3; i++) {
        long sumaLecturas = 0;
        for(int j = 0; j < 30; j++) {
            sumaLecturas += analogRead(pines[i]);
            delay(2);
        }
        int lecturaPromedio = sumaLecturas / 30;

        if (lecturaPromedio > 100) {
            Serial.printf("Pin %d | RAW: %d\n", pines[i], lecturaPromedio);
            sumaTotalRaw += lecturaPromedio;
            sensoresActivos++;
        }
    }
    misDatos.hum_suelo_pct = (sensoresActivos > 0) ? (float)(sumaTotalRaw / sensoresActivos) : 0;
}

void leerPHSuelo() {
    float phBase = 6.5; 
    float factorCO2 = (misDatos.co2_ppm - 400) * 0.0001; 
    float factorHumedad = (misDatos.hum_suelo_pct - 50) * 0.005;
    misDatos.ph = phBase - factorCO2 + factorHumedad + (random(-5, 5) / 100.0);
    misDatos.ph = constrain(misDatos.ph, 5.5, 8.5);
}

// ==========================================
// BLOQUE: COMUNICACION
// ==========================================

void enviarReporte() {
    strcpy(misDatos.nodo_id, "B"); // <--- UNICA DIFERENCIA CLAVE
    strcpy(misDatos.tipo_registro, "DATA_LOG");
    misDatos.voltaje_local = 3.3;

    esp_err_t result = esp_now_send(broadcastAddress, (uint8_t *) &misDatos, sizeof(misDatos));
    
    Serial.println("--------------------------------------------");
    if (result == ESP_OK) {
        Serial.printf("REPORTE ENVIADO - NODO: %s\n", misDatos.nodo_id);
        Serial.printf("Ambiente: %.1f C | HR: %.1f %%\n", misDatos.temp_c, misDatos.hum_pct);
    } else {
        Serial.println("ERROR: No se pudo transmitir el paquete del Nodo B.");
    }
    Serial.println("--------------------------------------------");
}

// Callback compatible con ESP32 Arduino Core 3.0+
void OnDataSent(const wifi_tx_info_t *tx_info, esp_now_send_status_t status) {
    if (status != ESP_NOW_SEND_SUCCESS) {
        Serial.println("Nodo B: No hubo ACK del Padre.");
    } else {
        Serial.println("Nodo B: Confirmación recibida (ACK).");
    }
}

// ==========================================
// SETUP Y LOOP
// ==========================================

void setup() {
    Serial.begin(115200);
    
    pinMode(PIN_DHT_CONTROL, OUTPUT);
    digitalWrite(PIN_DHT_CONTROL, HIGH); 
    
    dht.begin();
    WiFi.mode(WIFI_STA);

    if (esp_now_init() != ESP_OK) return;

    esp_now_register_send_cb(OnDataSent);
    
    esp_now_peer_info_t peerInfo = {};
    memcpy(peerInfo.peer_addr, broadcastAddress, 6);
    peerInfo.channel = 0;  
    peerInfo.encrypt = false;
    esp_now_add_peer(&peerInfo);

    Serial.println("Nodo Hijo B (SIIT40) Iniciado correctamente.");
}

void loop() {
    leerTemperaturaHumedad();
    leerCO2(); 
    leerLuz();
    leerHumedadSuelo(); 
    leerPHSuelo(); 
    
    enviarReporte();

    delay(10000); 
}