/*
 * File:   Camera.h
 * Liaison avec la caméra JeVois-Pro (module JauneRougeArUcoCpp).
 *
 * La caméra envoie, toutes les 100 ms, des trames au même format que le protocole
 * UART du robot : 0xFE | fonction | longueur | payload | checksum XOR.
 *
 * Câblage sur le connecteur "UART1" de la Carte Moteur V11 (115200 bauds 8N1, niveaux 3.3 V) :
 *   broche 1 : 3.3 V          -> NE PAS relier (la caméra a sa propre alimentation)
 *   broche 2 : GND            -> GND de la caméra
 *   broche 3 : UART1_TX (RP79, patte 70)  -> RX de la caméra (position du robot pour l'affichage)
 *   broche 4 : UART1_RX (RPI78, patte 69) <- TX de la caméra (trames ArUco)
 * Le connecteur "UART2" de la carte (RPI18 / RP98) reste utilisé par le PC (interface C#).
 *
 * Attention aux noms : le connecteur UART1 de la carte est piloté par le module UART2 du dsPIC
 * (et le connecteur UART2 par le module UART1), grâce au remappage des broches (PPS).
 */

#ifndef CAMERA_H
#define	CAMERA_H

/* ------------------------------------------------------------------------- */
/* A ADAPTER AU CABLAGE                                                       */
/* ------------------------------------------------------------------------- */

/* Broche qui reçoit le TX de la caméra : connecteur UART1 de la carte, broche 4 = RPI78. */
#ifndef CAMERA_U2RX_PIN
#define CAMERA_U2RX_PIN  78
#endif

/* Broche reliée au RX de la caméra, pour lui renvoyer la position calculée du robot
 * (affichage sur la JeVois-Pro) : connecteur UART1 de la carte, broche 3 = RP79.
 * -1 : pas d'envoi vers la caméra (tout le reste fonctionne). */
#ifndef CAMERA_U2TX_PIN
#define CAMERA_U2TX_PIN  79
#endif

/* Le montage de la caméra sur le robot et la position des ArUco sur le terrain
 * se règlent dans Localisation.h et Localisation.c. */

/* 1 : renvoie les trames caméra au PC sur l'UART1 (pour les voir dans l'interface).
 * 0 : pas de relais. */
#define CAMERA_RELAIS_PC 1

/* Au-delà de ce délai sans trame (ms), la caméra est considérée comme absente. */
#define CAMERA_TIMEOUT_MS 300

/* ------------------------------------------------------------------------- */
/* Protocole (codes identiques à TrameRobot.H côté caméra)                    */
/* ------------------------------------------------------------------------- */

#define CAMERA_ARUCO     0x0090
#define CAMERA_COULEURS  0x0091
#define CAMERA_ARUCO_AXES 0x0092
#define CAMERA_VECTEUR   0x0093
#define CAMERA_CHAINE    0x0094   /* liens Ar/C et C/Ar pour le chaînage de quaternions */

#define CAMERA_TAILLE_ARUCO     32
#define CAMERA_TAILLE_COULEURS  28
#define CAMERA_TAILLE_CHAINE    60

/* Champ etat de la trame ArUco */
#define CAMERA_POSE_OK              0
#define CAMERA_SANS_CALIBRATION     1
#define CAMERA_POSE_INVALIDE        2
#define CAMERA_AUCUN_MARQUEUR       3

#define CAMERA_COULEUR_ROUGE 0
#define CAMERA_COULEUR_JAUNE 1

typedef struct {
    float x_m;          /* à droite de la caméra */
    float z_m;          /* devant la caméra */
    float distance_m;
    unsigned char positionValide;
} CameraObjetSol;

typedef struct {
    /* ArUco (trame 0x0090) */
    unsigned char etat;         /* CAMERA_POSE_OK, ... */
    unsigned char nbMarqueurs;  /* nombre de marqueurs visibles */
    unsigned int id;            /* 0xFFFF si aucun */
    float distance_cm;
    float x_cm;                 /* repère caméra : à droite */
    float y_cm;                 /* repère caméra : vers le bas */
    float z_cm;                 /* repère caméra : devant */
    float angle_deg;            /* positif = marqueur à droite de la caméra */
    float u, v;                 /* centre dans l'image, 0..1 */
    unsigned long timestampAruco;
    unsigned char nouvelleTrameAruco;   /* mis à 1 à chaque réception, à remettre à 0 par l'utilisateur */

    /* Couleurs (trame 0x0091) */
    unsigned char nbObjets[2];          /* [CAMERA_COULEUR_ROUGE], [CAMERA_COULEUR_JAUNE] */
    CameraObjetSol plusProche[2];
    unsigned long timestampCouleurs;
    unsigned char nouvelleTrameCouleurs;

    /* Diagnostic */
    unsigned int nbTramesRecues;
    unsigned int nbErreursChecksum;
} CameraData;

extern volatile CameraData cameraData;

void InitUART2Camera(void);
/* Envoie une ligne de texte à la caméra (UART2 TX). Sans effet si CAMERA_U2TX_PIN vaut -1. */
void CameraEnvoyerTexte(const char* texte);
void CameraLoop(void);   /* à appeler dans la boucle while(1) du main */
void CameraProcessMessage(int msgFunction, int msgPayloadLength, unsigned char* msgPayload);

unsigned char CameraEstConnectee(void);
unsigned char CameraArucoVisible(void);   /* pose valide et récente */
/* Dernier marqueur vu, dans le repère du robot (m, x devant, y à gauche), calculé par chaînage
 * avec le montage de la caméra (Localisation.h). */
unsigned char CameraGetArucoRobot(float* x, float* y);
/* Même marqueur dans le repère de l'odométrie, par exemple comme waypoint pour le ghost. */
unsigned char CameraGetArucoTerrain(float* x, float* y);

#endif	/* CAMERA_H */
