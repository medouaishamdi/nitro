#include <esp_now.h>
#include <WiFi.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

// =================================================================
// NITRO - CODE MANETTE (version d'Aymen) + LIEN AVEC LE SITE + TÉLÉMÉTRIE
// TÉLÉMÉTRIE : la voiture répond à chaque ordre (voiture_nitro_telemetrie.ino).
// La manette mesure la force du signal (RSSI), la latence aller-retour et
// le % de messages perdus, les affiche sur le LCD (barres de signal) et
// les envoie au site : ligne  T,rssiVoiture,rssiManette,latence(0,1 ms),pertes%
//          EN USB  **ET**  SANS FIL (BLUETOOTH)
// Sans fil : le site (Chrome / Edge) se connecte en Bluetooth à la
// manette « NITRO-Manette » : bouton « Connecter sans fil (Bluetooth) ».
// Les messages sont les mêmes qu'en USB (N,... vers le site ; W,... et X
// depuis le site). L'USB marche toujours aussi.
// ARDUINO IDE : Outils > Partition Scheme > « Huge APP (3MB No OTA) »
// (Wi-Fi + Bluetooth ne rentrent pas dans la partition par défaut).
// Tout le code d'Aymen est gardé (adresse MAC, calibration, zone
// morte, affichage LCD en %). En plus :
//  1) la manette écrit sur l'USB ce qu'elle envoie à la voiture :
//       N,angle,vitesse,source      (source : M = joysticks, W = site)
//     -> le site affiche ANGLE / VITESSE / SOURCE et fait bouger la
//        voiture 3D pareil (mode Miroir)
//  2) elle lit les ordres du site sur l'USB :
//       W,angle,vitesse
//     -> elle les transmet à la voiture (mode Pilote)
// Règles de sécurité :
//  - les vrais joysticks sont TOUJOURS prioritaires sur le site
//  - si le site n'envoie plus rien pendant 0,3 s -> on l'ignore
//  - STOP VOCAL : le site envoie "X" -> arrêt immédiat (90 / 0).
//    On repart après avoir relâché les joysticks.
// IMPORTANT : fermer le Moniteur série d'Arduino IDE avant de
// connecter le site (sinon le port USB est déjà occupé).
// =================================================================

// =================================================================
// 1. ADRESSE MAC DE LA VOITURE (5C:01:3B:BE:E9:D4) - nouvel ESP32 de la voiture
// =================================================================
uint8_t adresseMacVoiture[] = {0x5C, 0x01, 0x3B, 0xBE, 0xE9, 0xD4};


// =================================================================
// 2. CONFIGURATION DE L'ÉCRAN LCD ET DES BROCHES
// =================================================================
LiquidCrystal_I2C lcd(0x27, 16, 2);

const int pinJoystickDirection = 34; // Joystick Gauche (Axe X - Direction)
const int pinJoystickGaz = 33;       // Joystick Droite (Axe Y - Gaz)

// Centres réels mesurés automatiquement au démarrage
int centreDirection = 1900;
int centreGaz = 1900;

// Zone morte élargie pour supprimer le drift au repos
const int zoneMorte = 350;

// Variables de lecture et de calcul
int valeurBruteDirection = 0;
int valeurBruteGaz = 0;
int pourcentageAffichageGaz = 0;


// =================================================================
// 3. STRUCTURE DES DONNÉES ENVOYÉES À LA VOITURE (ne pas changer)
// =================================================================
typedef struct struct_message {
  int angleServo;   // Valeur entre 45° (Gauche) et 135° (Droite)
  int vitessePWM;   // Valeur entre -255 (Arrière max) et +255 (Avant max)
} struct_message;

struct_message donneesEnvoyees;
esp_now_peer_info_t infosVoiture;


// =================================================================
// 4. ORDRES REÇUS DU SITE (USB OU BLUETOOTH)
// =================================================================
int angleWeb = 90;
int vitesseWeb = 0;
unsigned long dernierOrdreWeb = 0;
const unsigned long delaiWeb = 300;   // 0,3 s sans ordre -> on ignore le site
bool arretVocal = false;              // "X" reçu du site (stop vocal)
unsigned long arretDepuis = 0;
// Un tampon par source (USB et Bluetooth) pour reconstituer les lignes
struct Tampon { char ligne[32]; int pos; };
Tampon tamponUSB = {{0}, 0};
Tampon tamponBLE = {{0}, 0};

void traiterCaractere(Tampon &t, char c) {
  if (c == '\n' || c == '\r') {
    t.ligne[t.pos] = 0;
    if (t.pos == 1 && t.ligne[0] == 'X') {   // STOP VOCAL
      arretVocal = true;
      arretDepuis = millis();
      dernierOrdreWeb = 0;
    }
    int a, v;
    if (t.pos > 0 && sscanf(t.ligne, "W,%d,%d", &a, &v) == 2) {
      angleWeb = constrain(a, 45, 135);
      vitesseWeb = constrain(v, -255, 255);
      dernierOrdreWeb = millis();
    }
    t.pos = 0;
  } else if (t.pos < (int)sizeof(t.ligne) - 1) {
    t.ligne[t.pos++] = c;
  } else {
    t.pos = 0;  // ligne trop longue : on la jette
  }
}

void lireOrdresSite() {
  while (Serial.available()) {
    traiterCaractere(tamponUSB, (char)Serial.read());
  }
}


// =================================================================
// 5. BLUETOOTH (BLE) : service de type « UART » (Nordic UART)
// =================================================================
#define BLE_SERVICE "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define BLE_RX      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"   // le site écrit ici
#define BLE_TX      "6e400003-b5a3-f393-e0a9-e50e24dcca9e"   // la manette notifie ici

BLEServer *serveurBLE = nullptr;
BLECharacteristic *caracTX = nullptr;
volatile bool bleConnecte = false;
volatile bool relancerPub = false;

// Ordres reçus en Bluetooth : copiés dans une petite file, traités dans loop()
char fileBLE[64];
volatile int fileLong = 0;
portMUX_TYPE verrouFile = portMUX_INITIALIZER_UNLOCKED;   // la réception BLE tourne dans une autre tâche

class RappelsServeur : public BLEServerCallbacks {
  void onConnect(BLEServer *s) { bleConnecte = true; }
  void onDisconnect(BLEServer *s) { bleConnecte = false; relancerPub = true; }
};

class RappelsRX : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) {
    auto val = c->getValue();
    portENTER_CRITICAL(&verrouFile);
    for (size_t i = 0; i < val.length() && fileLong < (int)sizeof(fileBLE); i++) {
      fileBLE[fileLong++] = val[i];
    }
    portEXIT_CRITICAL(&verrouFile);
  }
};

void demarrerBLE() {
  BLEDevice::init("NITRO-Manette");
  serveurBLE = BLEDevice::createServer();
  serveurBLE->setCallbacks(new RappelsServeur());
  BLEService *service = serveurBLE->createService(BLE_SERVICE);
  caracTX = service->createCharacteristic(BLE_TX, BLECharacteristic::PROPERTY_NOTIFY);
  caracTX->addDescriptor(new BLE2902());
  BLECharacteristic *caracRX = service->createCharacteristic(
    BLE_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  caracRX->setCallbacks(new RappelsRX());
  service->start();
  BLEAdvertising *pub = BLEDevice::getAdvertising();
  pub->addServiceUUID(BLE_SERVICE);
  pub->setScanResponse(true);
  BLEDevice::startAdvertising();
  Serial.println("Bluetooth actif : NITRO-Manette");
}

void lireOrdresBLE() {
  if (fileLong == 0) return;
  char copie[64];
  portENTER_CRITICAL(&verrouFile);
  int n = fileLong;
  memcpy(copie, fileBLE, n);
  fileLong = 0;
  portEXIT_CRITICAL(&verrouFile);
  for (int i = 0; i < n; i++) traiterCaractere(tamponBLE, copie[i]);
}

void envoyerBLE(const char *texte) {
  if (!bleConnecte || caracTX == nullptr) return;
  caracTX->setValue((uint8_t *)texte, strlen(texte));
  caracTX->notify();
}


// =================================================================
// 6. TÉLÉMÉTRIE : réponses de la voiture
// =================================================================
typedef struct struct_retour {
  uint8_t  type;      // 'R'
  int8_t   rssi;      // signal reçu par la voiture (dBm)
  uint16_t compteur;
} struct_retour;

portMUX_TYPE verrouTele = portMUX_INITIALIZER_UNLOCKED;
volatile unsigned long dernierEnvoiMicros = 0;
volatile int envoisFenetre = 0, retoursFenetre = 0;
volatile long sommeRttMicros = 0;
volatile int8_t rssiVoiture = 0, rssiManette = 0;
unsigned long derniereTele = 0;
int niveauSignal = -1;   // -1 = pas de voiture, 0 à 4 = barres

// Réception d'un message de la voiture (accusé de réception)
void OnRetour(const esp_now_recv_info *info, const uint8_t *data, int len) {
  if (len != sizeof(struct_retour) || data[0] != 'R') return;
  struct_retour r;
  memcpy(&r, data, sizeof(r));
  unsigned long rtt = micros() - dernierEnvoiMicros;
  portENTER_CRITICAL(&verrouTele);
  retoursFenetre++;
  if (rtt < 200000) sommeRttMicros += rtt;
  rssiVoiture = r.rssi;
  rssiManette = (info->rx_ctrl != nullptr) ? (int8_t)info->rx_ctrl->rssi : 0;
  portEXIT_CRITICAL(&verrouTele);
}

// Barres de signal pour l'écran LCD (caractères personnalisés 0 à 4)
void creerBarres() {
  for (int n = 0; n <= 4; n++) {
    uint8_t c[8];
    for (int y = 0; y < 8; y++) {
      int hauteur = n * 2;                     // 0, 2, 4, 6, 8 lignes allumées
      c[y] = (7 - y) < hauteur ? 0b11111 : 0b00000;
    }
    lcd.createChar(n, c);
  }
}

// Toutes les 250 ms : calcul des statistiques, envoi au site, LCD
void calculerTelemetrie() {
  if (millis() - derniereTele < 250) return;
  derniereTele = millis();
  portENTER_CRITICAL(&verrouTele);
  int envois = envoisFenetre, retours = retoursFenetre;
  long somme = sommeRttMicros;
  int8_t rv = rssiVoiture, rm = rssiManette;
  envoisFenetre = 0; retoursFenetre = 0; sommeRttMicros = 0;
  portEXIT_CRITICAL(&verrouTele);

  int pertes = envois > 0 ? (100 * (envois - min(retours, envois))) / envois : 100;
  int latenceDixiemes = retours > 0 ? (int)(somme / retours / 100) : 0;   // en 0,1 ms
  int rssi = retours > 0 ? min((int)rv, (int)rm) : 0;                     // le plus faible des deux sens

  if (retours == 0) niveauSignal = -1;
  else if (rssi > -55) niveauSignal = 4;
  else if (rssi > -65) niveauSignal = 3;
  else if (rssi > -75) niveauSignal = 2;
  else if (rssi > -85) niveauSignal = 1;
  else niveauSignal = 0;

  char ligneTele[32];
  snprintf(ligneTele, sizeof(ligneTele), "T,%d,%d,%d,%d\n",
           retours > 0 ? (int)rv : 0, retours > 0 ? (int)rm : 0, latenceDixiemes, pertes);
  Serial.print(ligneTele);     // vers le site par USB
  envoyerBLE(ligneTele);       // et en Bluetooth

  lcd.setCursor(14, 0);        // barre de signal (ou x si la voiture ne répond pas)
  if (niveauSignal < 0) lcd.print("x");
  else lcd.write((uint8_t)niveauSignal);
}


void setup() {
  Serial.begin(115200);

  // Configuration des entrées analogiques des joysticks
  pinMode(pinJoystickDirection, INPUT);
  pinMode(pinJoystickGaz, INPUT);

  // Initialisation de l'écran LCD (SDA = Pin 21, SCL = Pin 22)
  lcd.init();
  lcd.backlight();
  lcd.clear();
  lcd.setCursor(0, 0);
  creerBarres();
  lcd.setCursor(0, 0);
  lcd.print("CALIBRATION...");

  // -----------------------------------------------------------------
  // AUTO-CALIBRATION DU POINT MILIEU DES DEUX JOYSTICKS (Anti-Drift)
  // -----------------------------------------------------------------
  long sommeDirection = 0;
  long sommeGaz = 0;

  for (int i = 0; i < 20; i = i + 1) {
    sommeDirection = sommeDirection + analogRead(pinJoystickDirection);
    sommeGaz = sommeGaz + analogRead(pinJoystickGaz);
    delay(20);
  }

  centreDirection = sommeDirection / 20;
  centreGaz = sommeGaz / 20;

  Serial.print("Centre Direction calibre a : ");
  Serial.println(centreDirection);
  Serial.print("Centre Gaz calibre a : ");
  Serial.println(centreGaz);

  // Affichage des titres sur l'écran LCD
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("DIR    | GAZ    ");

  // Passage du Wi-Fi en mode Station
  WiFi.mode(WIFI_STA);

  // Initialisation du protocole ESP-NOW
  // (en cas d'erreur, on n'arrête PAS le programme : le lien USB avec
  //  le site doit continuer à marcher, même sans voiture)
  if (esp_now_init() != ESP_OK) {
    Serial.println("Erreur lors de l'initialisation d'ESP-NOW");
  } else {
    memcpy(infosVoiture.peer_addr, adresseMacVoiture, 6);
    infosVoiture.channel = 0;
    infosVoiture.encrypt = false;
    esp_now_register_recv_cb(OnRetour);   // réponses de la voiture (télémétrie)
    if (esp_now_add_peer(&infosVoiture) != ESP_OK) {
      Serial.println("Impossible d'ajouter la voiture en destinataire");
    }
  }
  demarrerBLE();
  Serial.println("NITRO manette prete (lien USB + Bluetooth)");
}


void loop() {
  // -----------------------------------------------------------------
  // 1. LECTURE DES DEUX JOYSTICKS (0 à 4095)
  // -----------------------------------------------------------------
  valeurBruteDirection = analogRead(pinJoystickDirection);
  valeurBruteGaz = analogRead(pinJoystickGaz);

  int angleJoy = 90;
  int vitesseJoy = 0;
  int pourcentJoy = 0;

  // -----------------------------------------------------------------
  // 2. CALCUL DE LA DIRECTION (identique au code d'Aymen)
  // -----------------------------------------------------------------
  if (valeurBruteDirection < (centreDirection - zoneMorte)) {
    angleJoy = map(valeurBruteDirection, 0, centreDirection - zoneMorte, 45, 90);
    angleJoy = constrain(angleJoy, 45, 90);
  }
  else if (valeurBruteDirection > (centreDirection + zoneMorte)) {
    angleJoy = map(valeurBruteDirection, centreDirection + zoneMorte, 4095, 90, 135);
    angleJoy = constrain(angleJoy, 90, 135);
  }

  // -----------------------------------------------------------------
  // 3. CALCUL DES GAZ AVANT / ARRIÈRE (identique au code d'Aymen)
  // -----------------------------------------------------------------
  if (valeurBruteGaz < (centreGaz - zoneMorte)) {
    vitesseJoy = map(valeurBruteGaz, 0, centreGaz - zoneMorte, -255, -70);
    vitesseJoy = constrain(vitesseJoy, -255, 0);
    pourcentJoy = map(valeurBruteGaz, 0, centreGaz - zoneMorte, -100, -1);
    pourcentJoy = constrain(pourcentJoy, -100, 0);
  }
  else if (valeurBruteGaz > (centreGaz + zoneMorte)) {
    vitesseJoy = map(valeurBruteGaz, centreGaz + zoneMorte, 4095, 70, 255);
    vitesseJoy = constrain(vitesseJoy, 0, 255);
    pourcentJoy = map(valeurBruteGaz, centreGaz + zoneMorte, 4095, 1, 100);
    pourcentJoy = constrain(pourcentJoy, 0, 100);
  }

  // -----------------------------------------------------------------
  // 4. QUI CONDUIT ? stop vocal > joysticks > site (s'il parle encore)
  // -----------------------------------------------------------------
  lireOrdresSite();
  lireOrdresBLE();
  if (relancerPub) { relancerPub = false; delay(200); BLEDevice::startAdvertising(); }
  bool joystickTouche = (angleJoy != 90) || (vitesseJoy != 0);
  bool siteActif = (dernierOrdreWeb != 0) && (millis() - dernierOrdreWeb < delaiWeb);
  char source = 'M';

  // le stop vocal dure jusqu'à ce qu'on relâche les joysticks (0,8 s minimum)
  if (arretVocal && !joystickTouche && millis() - arretDepuis > 800) {
    arretVocal = false;
  }

  if (arretVocal) {
    donneesEnvoyees.angleServo = 90;
    donneesEnvoyees.vitessePWM = 0;
    pourcentageAffichageGaz = 0;
    source = 'V';
  } else if (!joystickTouche && siteActif) {
    donneesEnvoyees.angleServo = angleWeb;
    donneesEnvoyees.vitessePWM = vitesseWeb;
    pourcentageAffichageGaz = (vitesseWeb * 100) / 255;
    source = 'W';
  } else {
    donneesEnvoyees.angleServo = angleJoy;
    donneesEnvoyees.vitessePWM = vitesseJoy;
    pourcentageAffichageGaz = pourcentJoy;
  }

  // -----------------------------------------------------------------
  // 5. ENVOI SANS FIL À LA VOITURE VIA ESP-NOW
  // -----------------------------------------------------------------
  portENTER_CRITICAL(&verrouTele);
  envoisFenetre++;
  dernierEnvoiMicros = micros();
  portEXIT_CRITICAL(&verrouTele);
  esp_now_send(adresseMacVoiture, (uint8_t *) &donneesEnvoyees, sizeof(donneesEnvoyees));

  // -----------------------------------------------------------------
  // 6. ENVOI AU SITE (USB + BLUETOOTH) : N,angle,vitesse,source
  //    (c'est cette ligne qui fait apparaître les chiffres sur le site)
  // -----------------------------------------------------------------
  char ligneSite[24];
  snprintf(ligneSite, sizeof(ligneSite), "N,%d,%d,%c\n",
           donneesEnvoyees.angleServo, donneesEnvoyees.vitessePWM, source);
  Serial.print(ligneSite);      // par USB
  envoyerBLE(ligneSite);        // et sans fil (si le site est connecté en Bluetooth)
  calculerTelemetrie();         // signal, latence, pertes (toutes les 250 ms)

  // -----------------------------------------------------------------
  // 7. ÉCRAN LCD (identique au code d'Aymen, + W/S en haut à droite)
  // -----------------------------------------------------------------
  lcd.setCursor(15, 0);
  lcd.print(source == 'W' ? "W" : (source == 'V' ? "S" : " "));   // W = le site conduit, S = stop vocal

  lcd.setCursor(0, 1);
  if (donneesEnvoyees.angleServo < 88) {
    lcd.print("G:");
    lcd.print(donneesEnvoyees.angleServo);
    lcd.print("   ");
  }
  else if (donneesEnvoyees.angleServo > 92) {
    lcd.print("D:");
    lcd.print(donneesEnvoyees.angleServo);
    lcd.print("   ");
  }
  else {
    lcd.print("CENTRE ");
  }

  lcd.setCursor(7, 1);
  lcd.print("| ");

  lcd.setCursor(9, 1);
  if (pourcentageAffichageGaz > 0) {
    lcd.print("+");
    lcd.print(pourcentageAffichageGaz);
    lcd.print("%   ");
  }
  else if (pourcentageAffichageGaz < 0) {
    lcd.print(pourcentageAffichageGaz);
    lcd.print("%   ");
  }
  else {
    lcd.print("STOP   ");
  }

  // Envoi des commandes 20 fois par seconde
  delay(50);
}
