# NITRO — voiture radiocommandée ESP32

Projet de groupe ESIEE-IT (2026–2027) : une voiture radiocommandée **et sa manette**, construites de A à Z autour de deux cartes ESP32 qui se parlent en direct, sans box Internet.

**▶ Site du projet (jeu 3D) : https://medouaishamdi.github.io/nitro/**
**▶ Présentation : [PDF](presentation/NITRO-presentation.pdf) · [PowerPoint](presentation/NITRO-presentation.pptx)**

Équipe (ordre alphabétique) : Aymen Ellili · Mohamed Ouais Hamdi · Eya Moalla · Oussama Taieb

![Démo : la manette pilote la voiture](media/demo.jpg)

## Le principe

| | |
|---|---|
| Liaison | ESP32 → ESP32 en direct (Wi-Fi sans routeur), la manette reconnaît la voiture par son identifiant unique |
| Fréquence | 20 commandes par seconde (direction + vitesse) |
| Moteur | Le **pont en H L298N** commande le moteur arrière : vitesse (PWM) et sens de rotation (marche avant / arrière) |
| Énergie | Batterie 7,4 V : chemin 1 vers le moteur arrière (via la L298N), chemin 2 via un abaisseur réglé à 5 V (4,99 V mesurés) pour l'ESP32 et le servomoteur |
| Manette | ESP32, deux joysticks (gauche = direction, droite = vitesse), écran LCD 20×4 « DIR \| GAZ », conduite progressive |

### Arrêt au stand
Au début, une première **L298N** puis plusieurs modules **DRV8871** ne délivraient aucune tension en sortie (vérifié au multimètre). Une **L298N** neuve a réglé le problème.

## Avancement

**Fait (16 / 16 tâches retenues)**
- Voiture : ESP32, pont en H L298N pour le moteur, servomoteur de direction, double alimentation 7,4 V / 5 V, code angle + vitesse, la voiture avance, recule et tourne
- Manette : ESP32 + 2 joysticks, écran DIR | GAZ, conduite progressive à 20 envois/s
- Liaison directe ESP32 → ESP32 par identifiant unique
- Base de données SQLite reliée au site (sessions, télémétrie, événements, tours)

**À faire**
- Finir la coque de la manette (imprimée en 3D, en cours)

**Retiré** : LED, klaxon et calcul de la vitesse réelle (choix de l'équipe), capteur de température

## Le site : NITRO Arena

Le projet présenté sous forme de jeu de football 3D dans le navigateur (Three.js) :
- un but dans la cage **orange** affiche ce qui est fait, un but contre son camp (cage **bleue**) ce qu'il reste à faire ;
- cercles au sol (on s'arrête dessus, puis touche **O**) : projet, architecture, télémétrie, équipe, atelier photos ;
- l'écran géant du stade diffuse la vraie voiture en vidéo, avec un replay après chaque but ;
- l'écran en bas à gauche reproduit l'écran LCD de la vraie manette ;
- commandes : flèches / ZQSD, Maj = boost, H = klaxon ; sur téléphone, deux joysticks tactiles.
- **mode présentation** (touche **P**) : visite guidée en 9 étapes, dont l'assemblage 3D de la voiture pièce par pièce, → suivant, ← retour, compatible télécommande ;
- section Équipe : une **carte joueur** par membre, avec ses tâches faites, en cours et à faire ;
- **QR code** sur l'écran géant (et dans la présentation) pour ouvrir le site sur téléphone ;
- la liste des tâches s'enregistre automatiquement : rien n'est perdu en fermant la page.

### Connexion à la vraie manette : USB ou sans fil (Bluetooth)

- **USB** : bouton « Connecter la manette (USB) » (Web Serial).
- **Sans fil** : bouton « Connecter sans fil (Bluetooth) » (Web Bluetooth, Chrome ou Edge sur ordinateur ou Android). La manette doit avoir le code `arduino/manette_nitro_ble/manette_nitro_ble.ino` (Arduino IDE : *Partition Scheme* = **Huge APP**). Elle apparaît sous le nom « NITRO-Manette ».
- Les deux liaisons marchent sur le site (modes Miroir et Pilote, stop vocal, base de données) **et** dans le Grand Prix.

### Télémétrie radio (la voiture répond)

La voiture (`arduino/voiture_nitro_telemetrie`) renvoie un accusé de réception à chaque ordre. La manette (`arduino/manette_nitro_telemetrie`, Partition Scheme **Huge APP**) mesure la **force du signal (RSSI)**, la **latence aller-retour** et le **% de messages perdus**, les affiche sur le LCD (barres de signal) et les envoie au site (`T,rssiVoiture,rssiManette,latence,pertes`). Le site les montre en direct dans « Vraie voiture » et les enregistre dans la table `liaison` (vue `v_liaison`) : on peut mesurer la **portée** de la voiture.

### Base de données (bouton « Données »)

Une vraie base **SQLite** tourne dans le navigateur (sql.js, WebAssembly, dossier `vendor/`) et se sauvegarde toute seule (IndexedDB) :

- **Enregistrement automatique** : dès qu'on conduit (vraie voiture via la manette USB, ou voiture 3D au clavier), une session démarre ; 10 mesures par seconde ; fin après 8 s sans commande.
- **Tables** : `pilotes`, `sessions`, `telemetrie` (angle, vitesse PWM, qui conduit), `evenements` (connexion, perte de liaison, stop vocal, marche arrière, buts, klaxon, tours), `tours` (course du Labo).
- **Vues** `v_sessions` et `v_classement`, **trigger** qui calcule la durée, clés étrangères avec suppression en cascade.
- **Interface** : tableau de bord avec courbes, liste des sessions, console SQL avec requêtes d'exemple, schéma relationnel, export `.sqlite` (DB Browser for SQLite) et CSV, import, remise à zéro.

## Contenu du dépôt

```
index.html            le site (Three.js chargé depuis cdnjs)
db.js                 la base de données SQLite (enregistrement, tableau de bord, SQL)
vendor/               sql.js (SQLite en WebAssembly)
data/tasks.json       la liste des tâches affichée par le site
media/                photos et vidéos du prototype
presentation/         la présentation (PowerPoint avec transitions Morph, et PDF)
```

Pour l'ouvrir en local : `python -m http.server` dans ce dossier, puis http://localhost:8000.

---

*English summary — NITRO is an ESIEE-IT group project: a remote-controlled car and its custom controller, built around two ESP32 boards talking directly to each other (20 commands per second, the motor driven by an L298N H-bridge, dual 7.4 V / 5 V power). The project website (Three.js) shows the car in 3D, drives the real car over USB or Bluetooth, includes a Grand Prix mode and logs every session in a SQLite database.*
