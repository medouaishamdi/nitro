// =================================================================
// NITRO - CODE VOITURE (version d'Aymen, L298N) + TÉLÉMÉTRIE RETOUR
// Le pilotage est EXACTEMENT celui d'Aymen. En plus : à chaque ordre
// reçu, la voiture renvoie tout de suite un petit accusé de réception
// à la manette avec la force du signal reçu (RSSI, en dBm).
// La manette en déduit la latence (aller-retour) et les pertes.
// =================================================================
#include <esp_now.h>
#include <WiFi.h>
#include <ESP32Servo.h>

// =================================================================
// 1. DÉFINITION DES BROCHES ET RÉGLAGE DU CENTRE DU SERVOMOTEUR
// =================================================================
const int pinServo = 18; // Fil signal du servomoteur de direction

const int pinENA = 27;   // Broche ENA du L298N (Vitesse PWM)
const int pinIN1 = 25;   // Broche IN1 du L298N (Direction moteur A)
const int pinIN2 = 26;   // Broche IN2 du L298N (Direction moteur B)

// RÉGLAGE DU NEUTRE (TRIM) :
// Si les roues tirent à gauche à 90°, augmente cette valeur (ex: 95, 100 ou 105)
const int angleNeutre = 90;

Servo servoDirection;


// =================================================================
// 2. STRUCTURE DES DONNÉES REÇUES (Identique à la manette)
// =================================================================
typedef struct struct_message {
  int angleServo;   // De 45° à 135°
  int vitessePWM;   // De -255 à +255
} struct_message;

struct_message donneesRecues;

// Accusé de réception renvoyé à la manette (télémétrie)
typedef struct struct_retour {
  uint8_t  type;      // 'R' = retour voiture
  int8_t   rssi;      // force du signal reçu par la voiture (dBm, ex. -45)
  uint16_t compteur;  // nombre de messages reçus (modulo 65536)
} struct_retour;

struct_retour retour;
uint16_t messagesRecus = 0;
bool manetteAjoutee = false;
uint8_t adresseManette[6];
volatile int8_t rssiRecu = 0;
volatile bool reponseEnAttente = false;

// Envoi de l'accusé de réception (appelé dans loop)
void envoyerRetour() {
  if (!reponseEnAttente) return;
  reponseEnAttente = false;
  if (!manetteAjoutee) {                       // on apprend l'adresse de la manette
    esp_now_peer_info_t pair = {};
    memcpy(pair.peer_addr, adresseManette, 6);
    pair.channel = 0;
    pair.encrypt = false;
    if (esp_now_is_peer_exist(adresseManette) || esp_now_add_peer(&pair) == ESP_OK) manetteAjoutee = true;
  }
  if (!manetteAjoutee) return;
  retour.type = 'R';
  retour.rssi = rssiRecu;
  retour.compteur = messagesRecus;
  esp_now_send(adresseManette, (uint8_t *)&retour, sizeof(retour));
}

// Sécurité en cas de coupure de la manette
unsigned long dernierMessageRecu = 0;
const unsigned long delaiSecurite = 500;

// Timer pour l'affichage propre dans le Moniteur Série
unsigned long dernierAffichageSerie = 0;


// =================================================================
// 3. FONCTION DE PILOTAGE DU MODULE L298N
// =================================================================
void piloterMoteurL298N(int vitesse) {
  if (vitesse > 0) {
    // MARCHE AVANT : IN1 à HIGH, IN2 à LOW, et vitesse PWM sur ENA
    digitalWrite(pinIN1, HIGH);
    digitalWrite(pinIN2, LOW);
    analogWrite(pinENA, vitesse);
  } 
  else if (vitesse < 0) {
    // MARCHE ARRIÈRE : IN1 à LOW, IN2 à HIGH, et vitesse PWM positive sur ENA
    int vitesseArriere = abs(vitesse);
    digitalWrite(pinIN1, LOW);
    digitalWrite(pinIN2, HIGH);
    analogWrite(pinENA, vitesseArriere);
  } 
  else {
    // ARRÊT : Tout à zéro
    digitalWrite(pinIN1, LOW);
    digitalWrite(pinIN2, LOW);
    analogWrite(pinENA, 0);
  }
}


// =================================================================
// 4. RÉCEPTION ET ACTION IMMÉDIATE VIA ESP-NOW
// =================================================================
void OnDataRecv(const esp_now_recv_info * info, const uint8_t *incomingData, int len) {
  // --- TÉLÉMÉTRIE : on note qui a envoyé et la force du signal ---
  // (la réponse est envoyée dans loop(), pas ici : la fonction de
  //  réception Wi-Fi doit rester très courte)
  messagesRecus++;
  memcpy(adresseManette, info->src_addr, 6);
  rssiRecu = (info->rx_ctrl != nullptr) ? (int8_t)info->rx_ctrl->rssi : 0;
  reponseEnAttente = true;
  // --- fin télémétrie, le reste est le code d'Aymen ---

  memcpy(&donneesRecues, incomingData, sizeof(donneesRecues));
  dernierMessageRecu = millis();

  // Application du décalage (Trim) autour de la position neutre
  int decalage = donneesRecues.angleServo - 90;
  int angleCorrige = constrain(angleNeutre + decalage, 40, 140);

  // Application immédiate de la direction et des gaz
  servoDirection.write(angleCorrige);
  piloterMoteurL298N(donneesRecues.vitessePWM);
}


void setup() {
  Serial.begin(115200);

  // Allocation du Timer 0 pour le servomoteur
  ESP32PWM::allocateTimer(0);
  servoDirection.setPeriodHertz(50);

  // On envoie la position neutre AVANT d'attacher le servo pour éviter le coup à gauche
  servoDirection.write(angleNeutre);
  servoDirection.attach(pinServo, 500, 2400);

  // Configuration des broches de sens du L298N en sorties numériques
  pinMode(pinIN1, OUTPUT);
  pinMode(pinIN2, OUTPUT);

  // Initialisation du PWM de vitesse (ENA) à 0
  analogWrite(pinENA, 0);

  // Position de départ sécurisée (Roues droites et moteur arrêté)
  donneesRecues.angleServo = 90;
  donneesRecues.vitessePWM = 0;
  piloterMoteurL298N(0);

  // Activation du Wi-Fi en mode Station sans mise en veille
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("Erreur d'initialisation ESP-NOW");
    return;
  }

  esp_now_register_recv_cb(OnDataRecv);
}


void loop() {
  // Télémétrie : réponse à la manette (latence + force du signal)
  envoyerRetour();

  // Vérification de la sécurité anti-perte de signal
  if (millis() - dernierMessageRecu > delaiSecurite) {
    piloterMoteurL298N(0);
    servoDirection.write(angleNeutre);
  }

  // Affichage de la position du servomoteur toutes les 200 ms dans le Moniteur Série
  if (millis() - dernierAffichageSerie >= 200) {
    dernierAffichageSerie = millis();

    int decalage = donneesRecues.angleServo - 90;
    int angleActuelServo = constrain(angleNeutre + decalage, 40, 140);

    Serial.print("Angle manette : ");
    Serial.print(donneesRecues.angleServo);
    Serial.print(" deg | Position reelle Servo : ");
    Serial.print(angleActuelServo);
    Serial.print(" deg | Gaz PWM : ");
    Serial.println(donneesRecues.vitessePWM);
  }

  delay(5);
}