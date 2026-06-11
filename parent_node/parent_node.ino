#include <esp_now.h>
#include <WiFi.h>
#include <SPI.h>
#include <SD.h>
#include <RTClib.h>
#include <WebServer.h>
#include <Preferences.h>

#define PIN_VALVULA_A 2
#define PIN_VALVULA_B 4
#define PIN_FLUJO_A 15
#define PIN_FLUJO_B 13
#define SD_CS 5
#define VALVULA_ABIERTA LOW   
#define VALVULA_CERRADA HIGH 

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

struct ConfigZona {
    float vol_objetivo; 
    int frecuencia_hrs;  
    int umbral_raw;  
    bool activa;   
};

struct_telemetria datosA, datosB;
ConfigZona confA, confB;
RTC_DS3231 rtc;
WebServer server(80);
Preferences prefs;

float volManualA = 0, volManualB = 0;
bool regandoManualA = false, regandoManualB = false;

float litrosAlEmpezarA = 0, litrosAlEmpezarB = 0;
bool cicloAutoEnProgresoA = false, cicloAutoEnProgresoB = false;
DateTime ultimoRiegoA, ultimoRiegoB; 

volatile long pulsosA = 0, pulsosB = 0;
float caudalA = 0, caudalB = 0;
float totalLA = 0, totalLB = 0;
bool valvulaA = false, valvulaB = false;


unsigned long lastA = 0, lastB = 0; 
unsigned long t_caudal = 0;     
unsigned long t_log = 0; 

bool masterRiegoAutoHabilitado = false;

void IRAM_ATTR isoA() { pulsosA++; }
void IRAM_ATTR isoB() { pulsosB++; }

#define MAX_RIEGO_MS 600000
unsigned long t_aperturaA = 0, t_aperturaB = 0;
bool errorSensorA = false, errorSensorB = false; 

unsigned long t_ultimo_segundo_A = 0;
unsigned long t_ultimo_segundo_B = 0;

unsigned long t_apertura_valvulaA = 0;
unsigned long t_apertura_valvulaB = 0;

unsigned long t_inicio_flujo_A = 0, t_inicio_flujo_B = 0;
bool errorFaltaAguaA = false, errorFaltaAguaB = false;

void cargarConfig() {
    prefs.begin("siit40", true);
    
    confA.vol_objetivo = prefs.getFloat("A_vol", 0.0);
    confA.frecuencia_hrs = prefs.getInt("A_freq", 0);
    confA.umbral_raw = prefs.getInt("A_raw", 4095);
    confA.activa = prefs.getBool("A_act", false);
    
    confB.vol_objetivo = prefs.getFloat("B_vol", 0.0);
    confB.frecuencia_hrs = prefs.getInt("B_freq", 0);
    confB.umbral_raw = prefs.getInt("B_raw", 4095);
    confB.activa = prefs.getBool("B_act", false);
    
    prefs.end();
    Serial.println("Configuracion de recetas cargada desde memoria.");
}

String getPath() {
    DateTime now = rtc.now();
    char path[15];
    sprintf(path, "/%02d%02d%02d.json", now.day(), now.month(), (now.year() % 100));
    return String(path);
}

String dateToString(DateTime dt) {
    char buffer[20];
    sprintf(buffer, "%02d/%02d %02d:%02d", dt.day(), dt.month(), dt.hour(), dt.minute());
    return String(buffer);
}

String getFullTimestamp() {
    DateTime now = rtc.now();
    char buffer[25];
    sprintf(buffer, "%04d/%02d/%02d %02d:%02d:%02d", 
            now.year(), now.month(), now.day(), 
            now.hour(), now.minute(), now.second());
    return String(buffer);
}

String construirJSONIdentico(String nodo) {
    struct_telemetria* d = (nodo == "A") ? &datosA : &datosB;
    bool vlv = (nodo == "A") ? valvulaA : valvulaB;
    bool man = (nodo == "A") ? regandoManualA : regandoManualB;
    float cau = (nodo == "A") ? caudalA : caudalB;
    float tot = (nodo == "A") ? totalLA : totalLB;
    bool vivo = (nodo == "A") ? (millis() - lastA < 60000) : (millis() - lastB < 60000);
    String desc = vivo ? "Lectura Exitosa" : "Nodo fuera de linea";

    uint64_t total = SD.totalBytes();
    uint64_t usado = SD.usedBytes();
    int memPct = (total > 0) ? (int)(100 - (usado * 100 / total)) : 0;
    String s = "{";
    s += "\"TS\":\"" + getFullTimestamp() + "\",";
    s += "\"Nodo_ID\":\"" + nodo + "\",";
    s += "\"Descripcion\":\"" + desc + "\",";
    s += "\"Estado_Actuadores\":{";
    s += "\"Valvula\":" + String(vlv ? 1 : 0) + ",";
    s += "\"Manual\":" + String(man ? 1 : 0);
    s += "},";
    s += "\"Metricas_Agua\":{";
    s += "\"Lmin\":" + String(cau, 2) + ",";
    s += "\"Total_L\":" + String(tot, 2);
    s += "},";
    s += "\"Metricas_Ambientales\":{";
    s += "\"Suelo_RAW\":" + String(vivo ? d->hum_suelo_pct : 0.0, 1) + ",";
    s += "\"Temp_C\":" + String(vivo ? d->temp_c : 0.0, 1) + ",";
    s += "\"Hum_Pct\":" + String(vivo ? d->hum_pct : 0.0, 1) + ",";
    s += "\"pH\":" + String(vivo ? d->ph : 0.0, 2) + ",";
    s += "\"CO2\":" + String(vivo ? d->co2_ppm : 0) + ",";
    s += "\"Lux\":" + String(vivo ? d->luz_lux : 0);
    s += "},";
    s += "\"Sistema\":{";
    s += "\"Memoria_SD_Pct\":" + String(memPct);
    s += "}";
    s += "}";
    return s;
}

void logSD(String nodo) {
    String path = getPath();
    File f = SD.open(path, FILE_APPEND);
    
    if (!f) {
        Serial.println("!!!! ERROR: No se pudo abrir/crear: " + path);
        return;
    }

    String j = construirJSONIdentico(nodo); 
    size_t bytesEscritos = f.println(j);
    f.flush(); 
    
    if (bytesEscritos > 0) {
        Serial.println("\n>SD: Log guardado para Nodo " + nodo + " <");
        Serial.println("--------------------------------\n");
    } else {
        Serial.println("!!!! ERROR CRÍTICO: Fallo al escribir en SD !!!!");
    }
    
    f.close();
}

void reporteSerialRapido() {
    Serial.println("\n=============================================");
    Serial.printf(" MONITOR SIIT40 | %s\n", getFullTimestamp().c_str());
    Serial.println("=============================================");
    
    bool vivoA = (millis() - lastA < 60000);
    Serial.printf("ZONA A: [%s] | Suelo: %.0f | Vlv: %d | Tot: %.2fL\n", 
                  vivoA ? "OK" : "OFF", datosA.hum_suelo_pct, valvulaA, totalLA);
                  
    bool vivoB = (millis() - lastB < 60000);
    Serial.printf("ZONA B: [%s] | Suelo: %.0f | Vlv: %d | Tot: %.2fL\n", 
                  vivoB ? "OK" : "OFF", datosB.hum_suelo_pct, valvulaB, totalLB);
    
    Serial.println("=============================================\n");
}

void procesarRiego() {
    DateTime ahora = rtc.now();
    if (regandoManualA) {
        if (millis() - t_ultimo_segundo_A >= 1000) {
            if (caudalA > 0) {
                volManualA -= (caudalA / 60.0);
            }
            t_ultimo_segundo_A = millis();
        }
        if (volManualA <= 0) {
            regandoManualA = false;
            valvulaA = false;
            Serial.println("Zona A: Riego manual finalizado.");
        } else {
            valvulaA = true;
        }
    }
    else if (masterRiegoAutoHabilitado && confA.activa) {
        TimeSpan diferencia = ahora - ultimoRiegoA;
        if ((diferencia.totalseconds() / 3600) >= confA.frecuencia_hrs) {
            if (datosA.hum_suelo_pct > confA.umbral_raw) {
                if (!cicloAutoEnProgresoA) {
                    litrosAlEmpezarA = totalLA;
                    cicloAutoEnProgresoA = true;
                    Serial.println("Zona A: Iniciando ciclo automatico por receta.");
                }
                if (totalLA - litrosAlEmpezarA < confA.vol_objetivo) {
                    valvulaA = true;
                } else {
                    valvulaA = false;
                    cicloAutoEnProgresoA = false;
                    ultimoRiegoA = ahora;
                    Serial.println("Zona A: Ciclo completado.");
                }
            } else {
                ultimoRiegoA = ahora;
                valvulaA = false;
            }
        }
    } else {
        valvulaA = false;
    }

    if (valvulaA) {
        if (t_apertura_valvulaA == 0) t_apertura_valvulaA = millis(); 
        if (millis() - t_apertura_valvulaA > 180000 && caudalA <= 0.01) { 
            valvulaA = false;
            regandoManualA = false;
            cicloAutoEnProgresoA = false;
            Serial.println("ALERTA A: Riego cancelado por falta de agua.");
        }
    } else {
        t_apertura_valvulaA = 0;
    }
    digitalWrite(PIN_VALVULA_A, valvulaA ? VALVULA_ABIERTA : VALVULA_CERRADA);


    // --- LÓGICA ZONA B (TU CÓDIGO ORIGINAL) ---
    if (regandoManualB) {
        if (millis() - t_ultimo_segundo_B >= 1000) {
            if (caudalB > 0) {
                volManualB -= (caudalB / 60.0);
            }
            t_ultimo_segundo_B = millis();
        }
        if (volManualB <= 0) {
            regandoManualB = false;
            valvulaB = false;
            Serial.println("Zona B: Riego manual finalizado.");
        } else {
            valvulaB = true;
        }
    }
    else if (masterRiegoAutoHabilitado && confB.activa) {
        TimeSpan diferenciaB = ahora - ultimoRiegoB;
        if ((diferenciaB.totalseconds() / 3600) >= confB.frecuencia_hrs) {
            if (datosB.hum_suelo_pct > confB.umbral_raw) {
                if (!cicloAutoEnProgresoB) {
                    litrosAlEmpezarB = totalLB;
                    cicloAutoEnProgresoB = true;
                    Serial.println("Zona B: Iniciando ciclo automatico.");
                }
                if (totalLB - litrosAlEmpezarB < confB.vol_objetivo) {
                    valvulaB = true;
                } else {
                    valvulaB = false;
                    cicloAutoEnProgresoB = false;
                    ultimoRiegoB = ahora;
                    Serial.println("Zona B: Ciclo completado.");
                }
            } else {
                ultimoRiegoB = ahora;
                valvulaB = false;
            }
        }
    } else {
        valvulaB = false;
    }
    if (valvulaB) {
        if (t_apertura_valvulaB == 0) t_apertura_valvulaB = millis();
        if (millis() - t_apertura_valvulaB > 180000 && caudalB <= 0.01) {
            valvulaB = false;
            regandoManualB = false;
            cicloAutoEnProgresoB = false;
            Serial.println("ALERTA B: Riego cancelado por falta de agua.");
        }
    } else {
        t_apertura_valvulaB = 0;
    }
    digitalWrite(PIN_VALVULA_B, valvulaB ? VALVULA_ABIERTA : VALVULA_CERRADA);
}

void handleNow() {
    String j = "["; 
    j += construirJSONIdentico("A");
    j += ",";
    j += construirJSONIdentico("B");
    j += "]";
    server.send(200, "application/json", j);
}

void handleList() {
    String l = "{\"files\":[";
    File root = SD.open("/");
    File f = root.openNextFile();
    while (f) {
        l += "\"" + String(f.name()) + "\",";
        f = root.openNextFile();
    }
    if (l.endsWith(",")) l.remove(l.length() - 1);
    l += "]}";
    server.send(200, "application/json", l);
}

void handleManual() {
    char id = server.arg("id")[0];
    float litros = server.arg("litros").toFloat();

    if (id == 'A') {
        volManualA = litros;
        regandoManualA = true;
    } else if (id == 'B') {
        volManualB = litros;
        regandoManualB = true;
    }
    server.send(200, "text/plain", "Riego manual iniciado");
}

void handleStatus() {
    uint64_t total = SD.totalBytes();
    uint64_t usado = SD.usedBytes();
    int rssi = WiFi.RSSI();
    
    String j = "{";
    j += "\"sd_total_mb\":" + String((unsigned long)(total / (1024 * 1024))) + ",";
    j += "\"sd_usado_mb\":" + String((unsigned long)(usado / (1024 * 1024))) + ",";
    j += "\"sd_libre_pct\":" + String(100 - (usado * 100 / total)) + ",";
    j += "\"wifi_rssi\":" + String(rssi) + ",";
    j += "\"uptime_seg\":" + String(millis() / 1000);
    j += "}";
    server.send(200, "application/json", j);
}

void handleConfig() {
    if (!server.hasArg("id")) {
        server.send(400, "text/plain", "Falta ID");
        return;
    }

    char id = server.arg("id")[0];
    prefs.begin("siit40", false);

    if (id == 'A') {
        if (server.hasArg("vol"))  confA.vol_objetivo = server.arg("vol").toFloat();
        if (server.hasArg("freq")) confA.frecuencia_hrs = server.arg("freq").toInt();
        if (server.hasArg("raw"))  confA.umbral_raw = server.arg("raw").toInt();
        
        if (server.hasArg("act")) {
            confA.activa = (server.arg("act").toInt() == 1);
            if (!confA.activa) {
                regandoManualA = false;
                cicloAutoEnProgresoA = false;
                valvulaA = false;
                t_apertura_valvulaA = 0;
            }
        }
        
        if (confA.activa) {
            ultimoRiegoA = rtc.now();
        }

        prefs.putFloat("A_vol", confA.vol_objetivo);
        prefs.putInt("A_freq", confA.frecuencia_hrs);
        prefs.putInt("A_raw", confA.umbral_raw);
        prefs.putBool("A_act", confA.activa);
    } 
    else if (id == 'B') {
        if (server.hasArg("vol"))  confB.vol_objetivo = server.arg("vol").toFloat();
        if (server.hasArg("freq")) confB.frecuencia_hrs = server.arg("freq").toInt();
        if (server.hasArg("raw"))  confB.umbral_raw = server.arg("raw").toInt();
        
        if (server.hasArg("act")) {
            confB.activa = (server.arg("act").toInt() == 1);
            if (!confB.activa) {
                regandoManualB = false;
                cicloAutoEnProgresoB = false;
                valvulaB = false;
                t_apertura_valvulaB = 0;
            }
        }

        if (confB.activa) {
            ultimoRiegoB = rtc.now();
        }

        prefs.putFloat("B_vol", confB.vol_objetivo);
        prefs.putInt("B_freq", confB.frecuencia_hrs);
        prefs.putInt("B_raw", confB.umbral_raw);
        prefs.putBool("B_act", confB.activa);
    }

    prefs.end();
    server.send(200, "text/plain", "Configuracion guardada");
}

void handleGetConfig() {
    DateTime ahora = rtc.now();
    
    DateTime proximoA = ultimoRiegoA + TimeSpan(0, confA.frecuencia_hrs, 0, 0);
    long segundosParaA = (proximoA.unixtime() > ahora.unixtime()) ? proximoA.unixtime() - ahora.unixtime() : 0;

    DateTime proximoB = ultimoRiegoB + TimeSpan(0, confB.frecuencia_hrs, 0, 0);
    long segundosParaB = (proximoB.unixtime() > ahora.unixtime()) ? proximoB.unixtime() - ahora.unixtime() : 0;

    String j = "{";
    j += "\"A\":{";
    j += "\"activa\":" + String(confA.activa ? "true" : "false") + ",";
    j += "\"vol\":" + String(confA.vol_objetivo, 2) + ",";
    j += "\"freq\":" + String(confA.frecuencia_hrs) + ",";
    j += "\"umbral\":" + String(confA.umbral_raw) + ",";
    j += "\"ultimo\":\"" + dateToString(ultimoRiegoA) + "\",";
    j += "\"sig_en_seg\":" + String(segundosParaA);
    j += "},";

    j += "\"B\":{";
    j += "\"activa\":" + String(confB.activa ? "true" : "false") + ",";
    j += "\"vol\":" + String(confB.vol_objetivo, 2) + ",";
    j += "\"freq\":" + String(confB.frecuencia_hrs) + ",";
    j += "\"umbral\":" + String(confB.umbral_raw) + ",";
    j += "\"ultimo\":\"" + dateToString(ultimoRiegoB) + "\",";
    j += "\"sig_en_seg\":" + String(segundosParaB);
    j += "}";
    j += "}";

    server.send(200, "application/json", j);
}

void handleGetFile() {
    String fileName = "/" + server.arg("file");
    File f = SD.open(fileName, FILE_READ);
    if (!f) { server.send(404, "text/plain", "Archivo no encontrado"); return; }

    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "application/json", "");
    server.sendContent("["); 
    
    bool primero = true;
    while (f.available()) {
        String linea = f.readStringUntil('\n');
        linea.trim();
        if (linea.length() > 0) {
            if (!primero) server.sendContent(",");
            server.sendContent(linea);
            primero = false;
        }
    }
    server.sendContent("]"); 
    f.close();
}

void handleReset() {
    server.send(200, "text/plain", "Reiniciando ESP32...");
    delay(1000);
    ESP.restart();
}

void OnDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    struct_telemetria temp;
    memcpy(&temp, data, sizeof(temp));
    if (temp.nodo_id[0] == 'A') { datosA = temp; lastA = millis(); }
    else { datosB = temp; lastB = millis(); }
    
    if (millis() - t_log > 300000) { 
        logSD("A"); logSD("B");
        t_log = millis();
    }
}

void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println("\n*********************************************");
    Serial.println("* SISTEMA SIIT40 - INVERNADERO INTELIGENTE  *");
    Serial.println("* TESIS DE PREGRADO - 2025                  *");
    Serial.println("*********************************************");

    if (!rtc.begin()) {
        Serial.println("[!] ERROR: No se encuentra el modulo RTC");
    } else {
        DateTime inicio = rtc.now();
        Serial.printf("  FECHA/HORA: %04d/%02d/%02d %02d:%02d:%02d\n", 
                          inicio.year(), inicio.month(), inicio.day(), 
                          inicio.hour(), inicio.minute(), inicio.second());
                          
        if (rtc.lostPower()) { 
            Serial.println("[!] RTC perdio energia. Ajustando fecha de compilacion...");
            rtc.adjust(DateTime(F(__DATE__), F(__TIME__))); 
        }
    }

    SPI.begin(18, 19, 23, 5);
    if (!SD.begin(SD_CS)) {
        Serial.println("[!] ERROR: Tarjeta SD no detectada o falla en bus SPI");
    } else {
        Serial.printf("  ALMACENAMIENTO: SD detectada (%llu MB libres)\n", 
                      (SD.totalBytes() - SD.usedBytes()) / (1024 * 1024));
    }

    pinMode(PIN_VALVULA_A, OUTPUT); 
    pinMode(PIN_VALVULA_B, OUTPUT);
    digitalWrite(PIN_VALVULA_A, VALVULA_CERRADA); 
    digitalWrite(PIN_VALVULA_B, VALVULA_CERRADA);

    pinMode(PIN_FLUJO_A, INPUT_PULLUP); 
    pinMode(PIN_FLUJO_B, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(PIN_FLUJO_A), isoA, RISING); 
    attachInterrupt(digitalPinToInterrupt(PIN_FLUJO_B), isoB, RISING);

    cargarConfig();

    WiFi.softAP("SIIT40", "tesis invernadero 4.0");
    WiFi.mode(WIFI_AP_STA);

    if (esp_now_init() == ESP_OK) {
        esp_now_register_recv_cb(OnDataRecv);
        Serial.println("  COMUNICACION: ESP-NOW iniciado correctamente");
    } else {
        Serial.println("[!] ERROR: No se pudo iniciar ESP-NOW");
    }

    server.on("/now", handleNow);   
    server.on("/list", handleList);    
    server.on("/get", handleGetFile);      
    server.on("/manual", handleManual);    
    server.on("/get_config", handleGetConfig); 
    server.on("/config", handleConfig);   
    server.on("/reset", handleReset);
    server.begin();
    
    Serial.println("  MODO: WiFi AP (SIIT40) activo");
    Serial.println("  ESTADO: Servidor Web en puerto 80");
    Serial.println("  SISTEMA: Listo y monitoreando...");
    Serial.println("*********************************************\n");
}

void loop() {
    server.handleClient();
    procesarRiego();

    if (millis() - t_caudal > 1000) {
        noInterrupts();
        long pA = pulsosA; pulsosA = 0;
        long pB = pulsosB; pulsosB = 0;
        interrupts();
        caudalA = (float)pA / 7.5; totalLA += (caudalA / 60.0);
        caudalB = (float)pB / 7.5; totalLB += (caudalB / 60.0);
        t_caudal = millis();
    }

    if (millis() - t_log > 900000) {
        logSD("A");
        logSD("B");
        t_log = millis();
    }

    if (rtc.now().hour() == 0 && rtc.now().minute() == 0 && rtc.now().second() == 0) {
        totalLA = 0; totalLB = 0; 
    }
}