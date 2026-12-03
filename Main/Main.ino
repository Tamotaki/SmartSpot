#include <Wire.h>
#include "rgb_lcd.h"
#include <Servo.h>
#include <SPI.h>
#include <MFRC522.h>

//  Capteurs ultrasons HC-SR04 
const int trigPins[3] = {11, 9, 7};
const int echoPins[3] = {10, 8, 6};

//  LEDs d'état par place (allumée = libre, éteinte = occupée ou réservée) 
const int ledPins[3] = {30, 31, 32};

//  Lecteur RFID MFRC522 (SPI Mega : 50=MISO, 51=MOSI, 52=SCK, 53=SS) 
const int SS_PIN = 53;
const int RST_PIN = 5;
MFRC522 rfid(SS_PIN, RST_PIN);

//  LCD Grove 16x2 (Black on Yellow) V2.0 (I2C Mega : SDA=20, SCL=21) 
rgb_lcd lcd;

//  Barrière Servomoteur SG90 
const int pinServo = 46;
const int angleBarriereFermee = 90;
const int angleBarriereOuverte = 170; // 170° au lieu de 180° pour éviter la butée mécanique du SG90
const unsigned long delaiOuverture = 2500; // 2.5 s
const unsigned long dureeMouvementServo = 500; // Détache le servo après mouvement pour éviter qu'il saute
Servo barriereServo;

//  Paramètres 
const int totalPlaces = 3;
const float seuilPresence = 30.0; // cm
const int confirmationsRequises = 3; // Nb de mesures identiques avant de changer l'état (anti-clignotement)
const unsigned long intervalleEnvoi = 500; // ms

//  États 
bool placeOccupee[3] = {false, false, false};
bool placeReservee[3] = {false, false, false};
bool ledEtat[3] = {true, true, true};
int compteurPresence[3] = {0, 0, 0};
int compteurAbsence[3] = {0, 0, 0};

bool barriereOuverte = false;
unsigned long heureOuverture = 0;
unsigned long heureMouvementServo = 0;
bool servoActif = false;

unsigned long dernierBadgeDetecte = 0;
unsigned long dernierEnvoi = 0;
String bufferSerie = "";

// Cache pour éviter de rafraîchir le LCD inutilement
int dernierPlacesLibres = -1;
bool dernierBarriereOuverte = false;
bool dernierOccupee[3] = {false, false, false};
bool dernierReservee[3] = {false, false, false};

void setup() {
  Serial.begin(9600);

  // État initial des LEDs : allumé par défaut (places libres au démarrage)
  for (int i = 0; i < 3; i++) {
    pinMode(trigPins[i], OUTPUT);
    pinMode(echoPins[i], INPUT);
    pinMode(ledPins[i], OUTPUT);
    ledEtat[i] = true;
    digitalWrite(ledPins[i], HIGH);
  }

  // Initialisation LCD Grove I2C
  lcd.begin(16, 2);
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print("SmartSpot");
  lcd.setCursor(0, 1);
  lcd.print("Initialisation..");

  // Initialisation RFID MFRC522 + diagnostic
  SPI.begin();
  rfid.PCD_Init();
  rfid.PCD_SetAntennaGain(rfid.RxGain_max);
  byte versionRFID = rfid.PCD_ReadRegister(rfid.VersionReg);
  bool rfidOK = (versionRFID != 0x00 && versionRFID != 0xFF);

  Serial.print("{\"event\":\"rfid_init\",\"ok\":");
  Serial.print(rfidOK ? "true" : "false");
  Serial.print(",\"version\":\"0x");
  Serial.print(versionRFID, HEX);
  Serial.println("\"}");

  delay(800);
  lcd.setCursor(0, 1);
  if (rfidOK) {
    lcd.print("RFID: OK        ");
  } else {
    lcd.print("RFID: ERREUR    ");
  }

  // Initialisation Servomoteur
  fermerBarriere();
  delay(1000);

  lcd.clear();
}

void loop() {
  // 1. Lire les commandes venant du site web (réservations)
  lireCommandesSerie();

  // 2. Mesurer les 3 places avec filtrage anti-rebond (évite le clignotement des LEDs)
  int placesPrises = 0;
  for (int i = 0; i < 3; i++) {
    float dist = mesurerDistance(trigPins[i], echoPins[i]);
    bool detectionBrute = (dist > 0 && dist < seuilPresence);

    if (detectionBrute) {
      compteurPresence[i]++;
      compteurAbsence[i] = 0;
      if (compteurPresence[i] >= confirmationsRequises) {
        placeOccupee[i] = true;
      }
    } else {
      compteurAbsence[i]++;
      compteurPresence[i] = 0;
      if (compteurAbsence[i] >= confirmationsRequises) {
        placeOccupee[i] = false;
      }
    }

    // Une place est prise si elle est occupée physiquement OU réservée sur le site
    bool prise = placeOccupee[i] || placeReservee[i];
    bool libre = !prise;
    if (libre != ledEtat[i]) {
      ledEtat[i] = libre;
      digitalWrite(ledPins[i], libre ? HIGH : LOW);
    }

    if (prise) placesPrises++;
    delay(35); // Pause anti-interférence entre capteurs ultrasons
  }

  int placesLibres = totalPlaces - placesPrises;

  // 3. Gérer le badge RFID et la fermeture automatique non bloquante
  gererBadgeRFID(placesLibres);
  gererFermetureBarriere();
  gererReposServo();

  // 4. Mettre à jour le LCD uniquement si l'affichage change
  afficherLCD(placesLibres);

  // 5. Envoyer l'état au site web périodiquement
  if (millis() - dernierEnvoi >= intervalleEnvoi) {
    dernierEnvoi = millis();
    envoyerEtatSerie(placesPrises, placesLibres);
  }
}

float mesurerDistance(int trigPin, int echoPin) {
  digitalWrite(trigPin, LOW);
  delayMicroseconds(2);
  digitalWrite(trigPin, HIGH);
  delayMicroseconds(10);
  digitalWrite(trigPin, LOW);

  // Timeout 30 ms (~5 m) pour éviter de bloquer l'Arduino
  long duree = pulseIn(echoPin, HIGH, 30000);
  if (duree == 0) {
    return 999.0; // Aucun obstacle détecté
  }
  return duree * 0.0343 / 2.0;
}

void gererBadgeRFID(int placesLibres) {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    return;
  }

  unsigned long now = millis();
  if (now - dernierBadgeDetecte >= 2000) {
    dernierBadgeDetecte = now;

    // Envoi de l'UID au serveur web
    Serial.print("{\"event\":\"rfid\",\"uid\":\"");
    for (byte i = 0; i < rfid.uid.size; i++) {
      if (rfid.uid.uidByte[i] < 0x10) Serial.print("0");
      Serial.print(rfid.uid.uidByte[i], HEX);
    }
    Serial.println("\"}");

    // Ouvre la barrière (si tu veux bloquer quand complet, ajoute: if (placesLibres > 0))
    ouvrirBarriere();
  }

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
}

void ouvrirBarriere() {
  if (!barriereServo.attached()) {
    barriereServo.attach(pinServo);
  }
  barriereServo.write(angleBarriereOuverte);
  barriereOuverte = true;
  heureOuverture = millis();
  heureMouvementServo = millis();
  servoActif = true;
}

void fermerBarriere() {
  if (!barriereServo.attached()) {
    barriereServo.attach(pinServo);
  }
  barriereServo.write(angleBarriereFermee);
  barriereOuverte = false;
  heureMouvementServo = millis();
  servoActif = true;
}

void gererFermetureBarriere() {
  if (barriereOuverte && (millis() - heureOuverture >= delaiOuverture)) {
    fermerBarriere();
  }
}

void gererReposServo() {
  if (servoActif && (millis() - heureMouvementServo >= dureeMouvementServo)) {
    barriereServo.detach();
    servoActif = false;
  }
}

void lireCommandesSerie() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n') {
      bufferSerie.trim();
      // Format attendu : RES:<place 1-3>:<0 ou 1>  ex: RES:2:1
      if (bufferSerie.startsWith("RES:") && bufferSerie.length() >= 7) {
        int numPlace = bufferSerie.substring(4, 5).toInt();
        int etat = bufferSerie.substring(6, 7).toInt();
        if (numPlace >= 1 && numPlace <= 3) {
          placeReservee[numPlace - 1] = (etat == 1);
        }
      }
      bufferSerie = "";
    } else {
      bufferSerie += c;
    }
  }
}

void envoyerEtatSerie(int placesPrises, int placesLibres) {
  Serial.print("{\"p1\":"); Serial.print(placeOccupee[0] ? 1 : 0);
  Serial.print(",\"p2\":"); Serial.print(placeOccupee[1] ? 1 : 0);
  Serial.print(",\"p3\":"); Serial.print(placeOccupee[2] ? 1 : 0);
  Serial.print(",\"r1\":"); Serial.print(placeReservee[0] ? 1 : 0);
  Serial.print(",\"r2\":"); Serial.print(placeReservee[1] ? 1 : 0);
  Serial.print(",\"r3\":"); Serial.print(placeReservee[2] ? 1 : 0);
  Serial.print(",\"occupees\":"); Serial.print(placesPrises);
  Serial.print(",\"libres\":"); Serial.print(placesLibres);
  Serial.println("}");
}

void afficherLCD(int placesLibres) {
  bool change = (placesLibres != dernierPlacesLibres) || (barriereOuverte != dernierBarriereOuverte);
  for (int i = 0; i < 3; i++) {
    if (placeOccupee[i] != dernierOccupee[i] || placeReservee[i] != dernierReservee[i]) {
      change = true;
    }
  }
  if (!change) return;

  dernierPlacesLibres = placesLibres;
  dernierBarriereOuverte = barriereOuverte;
  for (int i = 0; i < 3; i++) {
    dernierOccupee[i] = placeOccupee[i];
    dernierReservee[i] = placeReservee[i];
  }

  lcd.setCursor(0, 0);
  lcd.print("Libres: ");
  lcd.print(placesLibres);
  lcd.print("  Bar:");
  lcd.print(barriereOuverte ? "O " : "F ");

  lcd.setCursor(0, 1);
  for (int i = 0; i < 3; i++) {
    lcd.print("P");
    lcd.print(i + 1);
    lcd.print(":");
    if (placeOccupee[i]) lcd.print("O");
    else if (placeReservee[i]) lcd.print("R");
    else lcd.print("L");
    if (i < 2) lcd.print(" ");
  }
  lcd.print("  ");
}
