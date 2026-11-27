/*
 * ESP32 - Estação Meteorológica Simplificada
 * - Sensores: DHT22 + BMP280
 * - Envio para Supabase (3 em 3 horas)
 * - LCD 16x2 com rotação de dados
 * - Atualização OTA via WiFi
 * - Código otimizado e simplificado
 * - COM ARMAZENAMENTO OFFLINE
 */

#include <WiFi.h>
#include <HTTPClient.h>
#include <Wire.h>
#include <Adafruit_BMP280.h>
#include <DHT.h>
#include <LiquidCrystal_I2C.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <time.h>
#include <Preferences.h>

// ========== CONFIGURAÇÃO DOS SENSORES ==========
#define DHTPIN 4
#define DHTTYPE DHT22
DHT dht(DHTPIN, DHTTYPE);
Adafruit_BMP280 bmp;

// ========== LCD I2C ==========
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ========== CONFIGURAÇÃO SUPABASE ==========
const String SUPABASE_URL = "https://jumfigqlnqplbpokqhvj.supabase.co";
const String SUPABASE_KEY = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJpc3MiOiJzdXBhYmFzZSIsInJlZiI6Imp1bWZpZ3FsbnFwbGJwb2txaHZqIiwicm9sZSI6ImFub24iLCJpYXQiOjE3MTMyOTE1NzIsImV4cCI6MjAyODg2NzU3Mn0.oa9VZXbP0CefDeswtrGknD03f5AfO3JJsfVUF3HXLlE";
const String TABLE_NAME = "clima";

// ========== REDES WiFi ==========
const char* wifi_networks[][2] = {
  {"Leonel", "37202834"},
  {"Aninha", "37202834"}
};
const int num_networks = 2;
String connected_ssid = "";

// ========== PINOS ==========
#define LED_PIN 5

// ========== VARIÁVEIS DOS SENSORES ==========
float temperatura = 0;
float umidade = 0;
float pressao = 0;
bool sensoresOK = false;

// ========== VARIÁVEIS DE CONTROLE ==========
int displayState = 0; // 0: TEMP, 1: UMID, 2: PRESS

// ========== INTERVALOS ==========
const unsigned long INTERVALO_SUPABASE = 3 * 60 * 60 * 1000; // 3 horas
const unsigned long INTERVALO_SENSORES = 5000; // 5 segundos
const unsigned long INTERVALO_LCD = 5000; // 5 segundos
const unsigned long VERIFICAR_PENDENTES = 60000; // 1 minuto

// ========== NTP (Horário de Brasília) ==========
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = -3 * 3600; // UTC-3
const int daylightOffset_sec = 0;

// ========== ARMAZENAMENTO PREFERENCES ==========
Preferences preferences;
const char* NAMESPACE = "supabase";
const char* KEY_INDEX = "idx";
const char* KEY_DATA = "data";

// ========== CARACTERES CUSTOMIZADOS ==========
byte grau[8] = {
  0b01110,
  0b01010,
  0b01110,
  0b00000,
  0b00000,
  0b00000,
  0b00000,
  0b00000
};

// ========== FUNÇÕES DE ARMAZENAMENTO OFFLINE ==========

void salvarDadosOffline(float temp, float umid, float press) {
  // Abrir preferences em modo leitura/escrita
  preferences.begin(NAMESPACE, false);
  
  // Obter índice atual
  int idx = preferences.getInt(KEY_INDEX, 0);
  
  // Verificar limite de armazenamento (ex: 100 registros)
  if (idx >= 100) {
    Serial.println("⚠️ Limite de armazenamento offline atingido!");
    preferences.end();
    return;
  }
  
  // Criar chave para este registro
  String dataKey = String(KEY_DATA) + "_" + String(idx);
  
  // Preparar dados
  struct {
    float temp;
    float hum;
    float press;
    time_t timestamp;
  } dadosOffline;
  
  dadosOffline.temp = temp;
  dadosOffline.hum = umid;
  dadosOffline.press = press;
  time(&dadosOffline.timestamp); // Timestamp atual
  
  // Salvar na preferences
  preferences.putBytes(dataKey.c_str(), &dadosOffline, sizeof(dadosOffline));
  
  // Incrementar e salvar índice
  idx++;
  preferences.putInt(KEY_INDEX, idx);
  
  preferences.end();
  
  Serial.printf("📦 Dados salvos offline (índice %d/%d)\n", idx, 100);
  
  // Mostrar no LCD
  lcd.clear();
  lcd.print("Dados salvos   ");
  lcd.setCursor(0, 1);
  lcd.printf("Offline: %d/100 ", idx);
  delay(2000);
}

bool enviarRegistroOffline(float temp, float hum, float press, time_t timestamp) {
  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  HTTPClient http;
  http.setTimeout(10000);
  
  String url = SUPABASE_URL + "/rest/v1/" + TABLE_NAME;
  
  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("apikey", SUPABASE_KEY);
  http.addHeader("Authorization", "Bearer " + SUPABASE_KEY);
  http.addHeader("Prefer", "return=minimal");

  // Criar JSON
  StaticJsonDocument<200> doc;
  doc["temperatura"] = temp;
  doc["umidade"] = hum;
  doc["pressao"] = press;

  // Opcional: adicionar timestamp original
  char timeStr[30];
  struct tm *timeinfo = localtime(&timestamp);
  strftime(timeStr, sizeof(timeStr), "%Y-%m-%d %H:%M:%S", timeinfo);
  doc["created_at"] = timeStr;

  String jsonString;
  serializeJson(doc, jsonString);

  int httpCode = http.POST(jsonString);
  http.end();

  return (httpCode == 201 || httpCode == 200);
}

bool enviarDadosPendentes() {
  // Abrir preferences
  preferences.begin(NAMESPACE, true); // Modo leitura
  
  int totalPendentes = preferences.getInt(KEY_INDEX, 0);
  
  if (totalPendentes == 0) {
    preferences.end();
    return true; // Nada pendente
  }
  
  Serial.printf("📤 Enviando %d registros pendentes...\n", totalPendentes);
  
  // Mostrar no LCD
  lcd.clear();
  lcd.print("Enviando dados ");
  lcd.setCursor(0, 1);
  lcd.printf("pendentes...   ");
  
  bool todosEnviados = true;
  
  // Enviar cada registro
  for (int i = 0; i < totalPendentes; i++) {
    String dataKey = String(KEY_DATA) + "_" + String(i);
    
    struct {
      float temp;
      float hum;
      float press;
      time_t timestamp;
    } dadosOffline;
    
    // Ler dados
    size_t bytesRead = preferences.getBytes(dataKey.c_str(), &dadosOffline, sizeof(dadosOffline));
    
    if (bytesRead == sizeof(dadosOffline)) {
      // Tentar enviar
      if (enviarRegistroOffline(dadosOffline.temp, dadosOffline.hum, dadosOffline.press, dadosOffline.timestamp)) {
        Serial.printf("✅ Registro %d enviado\n", i + 1);
        lcd.setCursor(0, 1);
        lcd.printf("Enviado %d/%d    ", i + 1, totalPendentes);
      } else {
        Serial.printf("❌ Falha no registro %d\n", i + 1);
        todosEnviados = false;
        break; // Parar se falhar
      }
    }
  }
  
  preferences.end();
  
  if (todosEnviados) {
    // Limpar memória
    preferences.begin(NAMESPACE, false);
    preferences.clear(); // Apaga todos os dados
    preferences.putInt(KEY_INDEX, 0);
    preferences.end();
    
    Serial.println("✅ Todos os dados pendentes enviados!");
    lcd.clear();
    lcd.print("Dados enviados ");
    lcd.setCursor(0, 1);
    lcd.print("Memoria limpa! ");
    delay(2000);
  }
  
  return todosEnviados;
}

// ========== FUNÇÕES PRINCIPAIS ==========

void setup_wifi() {
  Serial.println("\n=== ESCANEANDO REDES WiFi ===");
  
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(100);
  
  int n = WiFi.scanNetworks();
  Serial.printf("Redes encontradas: %d\n", n);
  
  if (n == 0) {
    Serial.println("❌ Nenhuma rede encontrada!");
    lcd.setCursor(0, 1);
    lcd.print("Sem redes      ");
    delay(5000);
    // Não reinicia mais, apenas continua em modo offline
    return;
  }

  // Estrutura para armazenar redes
  struct NetworkInfo {
    String ssid;
    String password;
    int rssi;
    bool found;
  };
  
  NetworkInfo networks[num_networks];
  
  // Inicializar
  for (int i = 0; i < num_networks; i++) {
    networks[i].ssid = wifi_networks[i][0];
    networks[i].password = wifi_networks[i][1];
    networks[i].rssi = -100;
    networks[i].found = false;
  }
  
  // Procurar nossas redes
  for (int i = 0; i < n; i++) {
    String scanned_ssid = WiFi.SSID(i);
    int scanned_rssi = WiFi.RSSI(i);
    
    for (int j = 0; j < num_networks; j++) {
      if (scanned_ssid == networks[j].ssid) {
        networks[j].rssi = scanned_rssi;
        networks[j].found = true;
        Serial.printf("  ✓ %s (%d dBm)\n", scanned_ssid.c_str(), scanned_rssi);
      }
    }
  }
  
  // Encontrar melhor rede
  int best_network = -1;
  int best_rssi = -100;
  
  for (int i = 0; i < num_networks; i++) {
    if (networks[i].found && networks[i].rssi > best_rssi) {
      best_rssi = networks[i].rssi;
      best_network = i;
    }
  }
  
  if (best_network == -1) {
    Serial.println("⚠️ Nenhuma rede conhecida - Modo offline");
    lcd.clear();
    lcd.print("WiFi: OFF      ");
    lcd.setCursor(0, 1);
    lcd.print("Modo offline   ");
    delay(2000);
    return;
  }
  
  // Conectar
  Serial.printf("Conectando a: %s\n", networks[best_network].ssid.c_str());
  connected_ssid = networks[best_network].ssid;
  
  lcd.clear();
  lcd.print("Conectando WiFi");
  lcd.setCursor(0, 1);
  lcd.print(networks[best_network].ssid.c_str());
  
  WiFi.begin(networks[best_network].ssid.c_str(), networks[best_network].password.c_str());
  
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("\n⚠️ Falha na conexão - Modo offline");
    lcd.clear();
    lcd.print("WiFi: FALHA    ");
    lcd.setCursor(0, 1);
    lcd.print("Modo offline   ");
    delay(2000);
    return;
  }
  
  Serial.println("\n✓ WiFi conectado!");
  Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());
  
  lcd.clear();
  lcd.print("WiFi: OK       ");
  lcd.setCursor(0, 1);
  lcd.print(WiFi.localIP());
  delay(2000);
  
  // Configurar NTP
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  
  WiFi.setSleep(false);
  WiFi.scanDelete();
  
  // Ao conectar, tentar enviar dados pendentes
  if (WiFi.status() == WL_CONNECTED) {
    enviarDadosPendentes();
  }
}

void setup_ota() {
  ArduinoOTA.setHostname("ESP32-Meteo");
  ArduinoOTA.setPassword("123");
  
  ArduinoOTA.onStart([]() {
    Serial.println("OTA: Iniciando...");
    lcd.clear();
    lcd.print("OTA: Atualizando");
  });
  
  ArduinoOTA.onEnd([]() {
    Serial.println("\nOTA: Concluído!");
    lcd.setCursor(0, 1);
    lcd.print("OTA: OK!       ");
  });
  
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    int percent = (progress / (total / 100));
    Serial.printf("Progresso: %u%%\r", percent);
    lcd.setCursor(0, 1);
    lcd.printf("Progresso: %3d%%", percent);
  });
  
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("Erro OTA [%u]: ", error);
    lcd.clear();
    lcd.print("OTA: ERRO!     ");
  });
  
  ArduinoOTA.begin();
  Serial.println("✓ OTA configurado");
}

bool initBMP280() {
  if (bmp.begin(0x76)) {
    Serial.println("✓ BMP280 em 0x76");
    return true;
  } else if (bmp.begin(0x77)) {
    Serial.println("✓ BMP280 em 0x77");
    return true;
  } else {
    Serial.println("❌ BMP280 não encontrado!");
    return false;
  }
}

void lerSensores() {
  float tempDHT = dht.readTemperature();
  float hum = dht.readHumidity();
  float tempBMP = bmp.readTemperature();
  float press = bmp.readPressure() / 100.0F; // Converter para hPa

  if (!isnan(tempDHT) && !isnan(hum) && !isnan(tempBMP) && !isnan(press)) {
    temperatura = (tempDHT + tempBMP) / 2.0; // Média das temperaturas
    umidade = hum;
    pressao = press;
    sensoresOK = true;
    
    Serial.println("\n📊 ===== LEITURA DOS SENSORES =====");
    Serial.printf("🌡️  Temperatura: %.1f°C\n", temperatura);
    Serial.printf("💧  Umidade: %.1f%%\n", umidade);
    Serial.printf("📊  Pressão: %.1f hPa\n", pressao);
    Serial.println("====================================\n");
  } else {
    Serial.println("❌ Erro na leitura dos sensores!");
    sensoresOK = false;
  }
}

bool enviarParaSupabase() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("❌ WiFi desconectado - Salvando offline");
    if (sensoresOK) {
      salvarDadosOffline(temperatura, umidade, pressao);
    }
    return false;
  }

  if (!sensoresOK) {
    Serial.println("❌ Sensores com erro!");
    return false;
  }

  HTTPClient http;
  http.setTimeout(10000);
  
  String url = SUPABASE_URL + "/rest/v1/" + TABLE_NAME;
  
  http.begin(url);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("apikey", SUPABASE_KEY);
  http.addHeader("Authorization", "Bearer " + SUPABASE_KEY);
  http.addHeader("Prefer", "return=minimal");

  // Criar JSON
  StaticJsonDocument<200> doc;
  doc["temperatura"] = temperatura;
  doc["umidade"] = umidade;
  doc["pressao"] = pressao;

  String jsonString;
  serializeJson(doc, jsonString);

  Serial.println("📤 Enviando para Supabase...");
  Serial.println("📦 JSON: " + jsonString);

  int httpCode = http.POST(jsonString);
  String response = http.getString();
  
  Serial.printf("📡 HTTP: %d\n", httpCode);
  Serial.println("📨 Resposta: " + response);

  http.end();

  if (httpCode == 201 || httpCode == 200) {
    Serial.println("✅ Dados enviados com sucesso!");
    return true;
  } else {
    Serial.println("❌ Erro ao enviar dados - Salvando offline");
    salvarDadosOffline(temperatura, umidade, pressao);
    return false;
  }
}

String getDiaSemana(int dia) {
  String dias[] = {"DOM", "SEG", "TER", "QUA", "QUI", "SEX", "SAB"};
  return dias[dia];
}

String getMes(int mes) {
  String meses[] = {"JAN", "FEV", "MAR", "ABR", "MAI", "JUN", 
                   "JUL", "AGO", "SET", "OUT", "NOV", "DEZ"};
  return meses[mes];
}

void atualizarLCD() {
  struct tm timeinfo;
  
  if (!getLocalTime(&timeinfo)) {
    lcd.clear();
    lcd.print("Sincronizando  ");
    lcd.setCursor(0, 1);
    lcd.print("horario...     ");
    return;
  }

  lcd.clear();
  
  // ========== LINHA SUPERIOR (FIXA) ==========
  // Formato: "SEG 25 FEV 14:30"
  lcd.setCursor(0, 0);
  lcd.print(getDiaSemana(timeinfo.tm_wday));
  lcd.print(" ");
  lcd.printf("%02d ", timeinfo.tm_mday);
  lcd.print(getMes(timeinfo.tm_mon));
  lcd.print(" ");
  lcd.printf("%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
  
  // ========== LINHA INFERIOR (ROTATIVA) ==========
  lcd.setCursor(0, 1);
  
  if (!sensoresOK) {
    lcd.print("AGUARDANDO...  ");
    return;
  }
  
  // Mostrar ícone de dados pendentes se houver
  preferences.begin(NAMESPACE, true);
  int pendentes = preferences.getInt(KEY_INDEX, 0);
  preferences.end();
  
  if (pendentes > 0) {
    lcd.setCursor(15, 0);
    lcd.print("*");
  }
  
  switch(displayState) {
    case 0: // TEMPERATURA
      lcd.print("TEMP: ");
      lcd.print(temperatura, 1);
      lcd.write(0); // Símbolo de grau
      lcd.print("C      ");
      break;
      
    case 1: // UMIDADE
      lcd.print("UMID: ");
      lcd.print(umidade, 1);
      lcd.print("%       ");
      break;
      
    case 2: // PRESSÃO
      lcd.print("PRESS: ");
      lcd.print(pressao, 1);
      lcd.print("hPa ");
      break;
  }
}

// ========== SETUP ==========
void setup() {
  Serial.begin(115200);
  delay(2000);
  
  Serial.println("\n╔════════════════════════════════════╗");
  Serial.println("║  ESP32 - Estação Meteorológica    ║");
  Serial.println("║  Supabase + OTA + LCD + OFFLINE   ║");
  Serial.println("╚════════════════════════════════════╝\n");
  
  // Inicializar Preferences
  preferences.begin(NAMESPACE, false);
  int pendentes = preferences.getInt(KEY_INDEX, 0);
  preferences.end();
  
  Serial.printf("📊 Registros pendentes: %d\n", pendentes);
  
  // LED
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // LCD
  lcd.init();
  lcd.backlight();
  lcd.createChar(0, grau);
  
  lcd.print("Iniciando...   ");
  if (pendentes > 0) {
    lcd.setCursor(0, 1);
    lcd.printf("Pendentes: %d   ", pendentes);
    delay(2000);
  }

  // Sensores
  Serial.println("🌡️ Inicializando DHT22...");
  dht.begin();
  delay(2000);

  Serial.println("🔍 Inicializando BMP280...");
  bool bmpOk = initBMP280();
  
  lcd.clear();
  if (bmpOk) {
    lcd.print("Sensores: OK   ");
    Serial.println("✅ Sensores OK");
  } else {
    lcd.print("BMP280: ERRO   ");
    Serial.println("❌ BMP280 falhou!");
  }
  delay(2000);

  // WiFi (agora não reinicia se falhar)
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(1000);
  
  lcd.clear();
  lcd.print("WiFi scan...   ");
  setup_wifi();
  
  // OTA
  if (WiFi.status() == WL_CONNECTED) {
    setup_ota();
  }
  
  // Primeira leitura dos sensores
  lerSensores();
  
  Serial.println("✅ Sistema operacional!");
}

// ========== LOOP ==========
void loop() {
  unsigned long currentMillis = millis();

  // ========== LED (pisca quando WiFi conectado, fixo quando offline) ==========
  static unsigned long ledMillis = 0;
  static bool ledState = false;
  
  if (WiFi.status() == WL_CONNECTED) {
    unsigned long intervalo = ledState ? 200 : 3000; // 200ms ON, 3s OFF
    
    if (currentMillis - ledMillis >= intervalo) {
      ledMillis = currentMillis;
      ledState = !ledState;
      digitalWrite(LED_PIN, ledState);
    }
  } else {
    // LED pisca lento em modo offline
    unsigned long intervalo = 2000; // 2 segundos
    
    if (currentMillis - ledMillis >= intervalo) {
      ledMillis = currentMillis;
      ledState = !ledState;
      digitalWrite(LED_PIN, ledState);
    }
  }

  // ========== VERIFICAR WiFi (a cada 30s) ==========
  static unsigned long wifiCheck = 0;
  if (currentMillis - wifiCheck > 30000) {
    wifiCheck = currentMillis;
    
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("⚠️ WiFi desconectado! Tentando reconectar...");
      WiFi.disconnect();
      delay(1000);
      setup_wifi(); // Tentar reconectar
    }
  }

  // ========== VERIFICAR DADOS PENDENTES (a cada 1 minuto) ==========
  static unsigned long pendentesCheck = 0;
  if (currentMillis - pendentesCheck > VERIFICAR_PENDENTES) {
    pendentesCheck = currentMillis;
    
    preferences.begin(NAMESPACE, true);
    int pendentes = preferences.getInt(KEY_INDEX, 0);
    preferences.end();
    
    if (pendentes > 0 && WiFi.status() == WL_CONNECTED) {
      Serial.printf("📤 Tentando enviar %d registros pendentes...\n", pendentes);
      enviarDadosPendentes();
    }
  }

  // ========== LER SENSORES (a cada 5s) ==========
  static unsigned long sensorMillis = 0;
  if (currentMillis - sensorMillis >= INTERVALO_SENSORES) {
    sensorMillis = currentMillis;
    lerSensores();
  }

  // ========== ENVIAR PARA SUPABASE (a cada 3 horas) ==========
  static unsigned long supabaseMillis = 0;
  static bool primeiroEnvio = true;
  
  if (primeiroEnvio || (currentMillis - supabaseMillis >= INTERVALO_SUPABASE)) {
    if (sensoresOK) {
      lcd.clear();
      lcd.print("Enviando para  ");
      lcd.setCursor(0, 1);
      lcd.print("Supabase...    ");
      
      bool sucesso = enviarParaSupabase();
      
      if (sucesso) {
        supabaseMillis = currentMillis;
        primeiroEnvio = false;
        
        lcd.clear();
        lcd.print("Supabase: OK   ");
        lcd.setCursor(0, 1);
        lcd.print("Prox: 3 horas  ");
        delay(3000);
        
        Serial.println("⏰ Próximo envio em 3 horas");
      } else {
        // Mensagem já é exibida dentro da função enviarParaSupabase
        delay(3000);
      }
    }
  }

  // ========== ATUALIZAR LCD (a cada 5s) ==========
  static unsigned long lcdMillis = 0;
  if (currentMillis - lcdMillis >= INTERVALO_LCD) {
    lcdMillis = currentMillis;
    
    // Rotacionar estado do display
    displayState = (displayState + 1) % 3;
    
    atualizarLCD();
  }

  // ========== OTA ==========
  if (WiFi.status() == WL_CONNECTED) {
    ArduinoOTA.handle();
  }

  delay(100);
}