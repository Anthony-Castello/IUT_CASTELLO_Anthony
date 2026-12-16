/*
 * File:   Camera.c
 * Réception des trames de la caméra JeVois-Pro sur l'UART2 (voir Camera.h).
 */

#include <xc.h>
#include <math.h>
#include "Camera.h"
#include "ChipConfig.h"
#include "IO.h"
#include "robot.h"
#include "timer.h"
#include "Toolbox.h"
#include "UART_Protocol.h"
#include "Localisation.h"

/* _RP<n>R : registre de sortie remappable de la broche RPn */
#define CAMERA_CONCAT(a, b, c) a##b##c
#define CAMERA_REGISTRE_TX(n) CAMERA_CONCAT(_RP, n, R)

#if CAMERA_U2RX_PIN < 0
#error "Camera.h : renseigner CAMERA_U2RX_PIN (numero RPn/RPIn de la broche ou arrive le TX de la camera)"
#endif

#define CAMERA_BAUDRATE 115200
#define CAMERA_BRGVAL ((FCY/CAMERA_BAUDRATE)/4)-1

#define CBRX2_BUFFER_SIZE 256
#define CAMERA_PAYLOAD_MAX 96 /* la plus grande trame caméra (0x0093) fait 80 octets */

volatile CameraData cameraData;

/* ------------------------------------------------------------------------- */
/* UART2 + buffer circulaire de réception                                     */
/* ------------------------------------------------------------------------- */

static volatile unsigned char cbRx2Buffer[CBRX2_BUFFER_SIZE];
static volatile int cbRx2Head = 0;
static volatile int cbRx2Tail = 0;

void InitUART2Camera(void) {
    UnlockIO();
    _U2RXR = CAMERA_U2RX_PIN; // RX UART2 <- broche reliée au TX de la caméra
    LockIO();

    U2MODEbits.STSEL = 0; // 1 bit de stop
    U2MODEbits.PDSEL = 0; // 8 bits, pas de parité
    U2MODEbits.ABAUD = 0; // pas d'auto-baud
    U2MODEbits.BRGH = 1;  // mode rapide, comme l'UART1
    U2BRG = CAMERA_BRGVAL;

    U2STAbits.URXISEL = 0; // interruption à chaque octet reçu
    IFS1bits.U2RXIF = 0;
    IEC1bits.U2RXIE = 1;

    U2MODEbits.UARTEN = 1;

#if CAMERA_U2TX_PIN >= 0
    // TX UART2 -> RX de la caméra : position calculée du robot, pour l'afficher sur la JeVois-Pro.
    UnlockIO();
    CAMERA_REGISTRE_TX(CAMERA_U2TX_PIN) = 0b000011; // fonction de sortie U2TX
    LockIO();
    U2STAbits.UTXISEL0 = 0; // interruption quand un octet passe dans le registre à décalage
    U2STAbits.UTXISEL1 = 0;
    IFS1bits.U2TXIF = 0;
    IEC1bits.U2TXIE = 1;
    U2STAbits.UTXEN = 1;
#endif
}

/* ------------------------------------------------------------------------- */
/* UART2 TX : buffer circulaire vers la caméra                                */
/* ------------------------------------------------------------------------- */

#define CBTX2_BUFFER_SIZE 256
static volatile unsigned char cbTx2Buffer[CBTX2_BUFFER_SIZE];
static volatile int cbTx2Head = 0;
static volatile int cbTx2Tail = 0;
static volatile unsigned char cbTx2EnCours = 0;

static void CameraEnvoyerOctetSuivant(void) {
    if (cbTx2Tail == cbTx2Head) {
        cbTx2EnCours = 0;
        return;
    }
    cbTx2EnCours = 1;
    U2TXREG = cbTx2Buffer[cbTx2Tail];
    cbTx2Tail = (cbTx2Tail + 1) % CBTX2_BUFFER_SIZE;
}

void CameraEnvoyerTexte(const char* texte) {
#if CAMERA_U2TX_PIN >= 0
    __builtin_disi(0x3FFF);
    while (*texte) {
        int suivant = (cbTx2Head + 1) % CBTX2_BUFFER_SIZE;
        if (suivant == cbTx2Tail)
            break; // buffer plein : la fin de la ligne est perdue, la suivante arrive 100 ms plus tard
        cbTx2Buffer[cbTx2Head] = (unsigned char) *texte++;
        cbTx2Head = suivant;
    }
    if (!cbTx2EnCours)
        CameraEnvoyerOctetSuivant();
    __builtin_disi(0x0000);
#else
    (void) texte;
#endif
}

void __attribute__((interrupt, no_auto_psv)) _U2TXInterrupt(void) {
    IFS1bits.U2TXIF = 0;
    CameraEnvoyerOctetSuivant();
}

void __attribute__((interrupt, no_auto_psv)) _U2RXInterrupt(void) {
    IFS1bits.U2RXIF = 0;
    if (U2STAbits.OERR == 1)
        U2STAbits.OERR = 0; // sinon l'UART arrête de recevoir
    while (U2STAbits.URXDA == 1) {
        unsigned char c = U2RXREG;
        int suivant = cbRx2Head + 1;
        if (suivant >= CBRX2_BUFFER_SIZE)
            suivant = 0;
        if (suivant != cbRx2Tail) { // buffer plein : l'octet est perdu, le checksum rejettera la trame
            cbRx2Buffer[cbRx2Head] = c;
            cbRx2Head = suivant;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Décodage : même machine à états que UartDecodeMessage, avec son propre état */
/* ------------------------------------------------------------------------- */

#define CAM_ATTENTE 0
#define CAM_FONCTION_MSB 1
#define CAM_FONCTION_LSB 2
#define CAM_LONGUEUR_MSB 3
#define CAM_LONGUEUR_LSB 4
#define CAM_PAYLOAD 5
#define CAM_CHECKSUM 6

static int camEtat = CAM_ATTENTE;
static int camFonction = 0;
static int camLongueur = 0;
static int camIndex = 0;
static unsigned char camPayload[CAMERA_PAYLOAD_MAX];

static void CameraDecodeOctet(unsigned char c) {
    switch (camEtat) {
        case CAM_ATTENTE:
            if (c == 0xFE)
                camEtat = CAM_FONCTION_MSB;
            break;
        case CAM_FONCTION_MSB:
            camFonction = (int) c << 8;
            camEtat = CAM_FONCTION_LSB;
            break;
        case CAM_FONCTION_LSB:
            camFonction += c;
            camEtat = CAM_LONGUEUR_MSB;
            break;
        case CAM_LONGUEUR_MSB:
            camLongueur = (int) c << 8;
            camEtat = CAM_LONGUEUR_LSB;
            break;
        case CAM_LONGUEUR_LSB:
            camLongueur += c;
            camIndex = 0;
            if (camLongueur > CAMERA_PAYLOAD_MAX)
                camEtat = CAM_ATTENTE; // trame impossible : on se resynchronise sur le prochain 0xFE
            else if (camLongueur == 0)
                camEtat = CAM_CHECKSUM;
            else
                camEtat = CAM_PAYLOAD;
            break;
        case CAM_PAYLOAD:
            camPayload[camIndex++] = c;
            if (camIndex >= camLongueur)
                camEtat = CAM_CHECKSUM;
            break;
        case CAM_CHECKSUM:
            if (UartCalculateChecksum(camFonction, camLongueur, camPayload) == c)
                CameraProcessMessage(camFonction, camLongueur, camPayload);
            else
                cameraData.nbErreursChecksum++;
            camEtat = CAM_ATTENTE;
            break;
        default:
            camEtat = CAM_ATTENTE;
            break;
    }
}

void CameraLoop(void) {
    while (cbRx2Tail != cbRx2Head) {
        unsigned char c = cbRx2Buffer[cbRx2Tail];
        int suivant = cbRx2Tail + 1;
        if (suivant >= CBRX2_BUFFER_SIZE)
            suivant = 0;
        cbRx2Tail = suivant;
        CameraDecodeOctet(c);
    }
}

/* ------------------------------------------------------------------------- */
/* Traitement des trames                                                      */
/* ------------------------------------------------------------------------- */

static unsigned int getUInt16LE(const unsigned char* p, int index) {
    return (unsigned int) p[index] | ((unsigned int) p[index + 1] << 8);
}

/* Appelée par CameraLoop (UART2) et aussi par UartProcessDecodedMessage (UART1),
 * ce qui permet de brancher la caméra sur l'UART1 si besoin. */
void CameraProcessMessage(int msgFunction, int msgPayloadLength, unsigned char* msgPayload) {
    int i;
    switch (msgFunction) {
        case CAMERA_ARUCO:
            if (msgPayloadLength != CAMERA_TAILLE_ARUCO)
                return;
            cameraData.etat = msgPayload[0];
            cameraData.nbMarqueurs = msgPayload[1];
            cameraData.id = getUInt16LE(msgPayload, 2);
            cameraData.distance_cm = getFloatFromBytes(msgPayload, 4);
            cameraData.x_cm = getFloatFromBytes(msgPayload, 8);
            cameraData.y_cm = getFloatFromBytes(msgPayload, 12);
            cameraData.z_cm = getFloatFromBytes(msgPayload, 16);
            cameraData.angle_deg = getFloatFromBytes(msgPayload, 20);
            cameraData.u = getFloatFromBytes(msgPayload, 24);
            cameraData.v = getFloatFromBytes(msgPayload, 28);
            cameraData.timestampAruco = timestamp;
            cameraData.nouvelleTrameAruco = 1;
            break;
        case CAMERA_COULEURS:
            if (msgPayloadLength != CAMERA_TAILLE_COULEURS)
                return;
            for (i = 0; i < 2; i++) {
                cameraData.nbObjets[i] = msgPayload[i];
                cameraData.plusProche[i].positionValide = (msgPayload[2] >> i) & 1;
                cameraData.plusProche[i].x_m = getFloatFromBytes(msgPayload, 4 + 12 * i);
                cameraData.plusProche[i].z_m = getFloatFromBytes(msgPayload, 8 + 12 * i);
                cameraData.plusProche[i].distance_m = getFloatFromBytes(msgPayload, 12 + 12 * i);
            }
            cameraData.timestampCouleurs = timestamp;
            cameraData.nouvelleTrameCouleurs = 1;
            break;
        case CAMERA_CHAINE:
            LocalisationTraiterChaine(msgPayload, msgPayloadLength); // calcule et envoie la position du robot
            break;
        default:
            return;
    }
    cameraData.nbTramesRecues++;
#if CAMERA_RELAIS_PC
    UartEncodeAndSendMessage(msgFunction, msgPayloadLength, msgPayload);
#endif
}

/* ------------------------------------------------------------------------- */
/* Accès simplifiés                                                           */
/* ------------------------------------------------------------------------- */

unsigned char CameraEstConnectee(void) {
    return cameraData.nbTramesRecues > 0 && (timestamp - cameraData.timestampAruco) < CAMERA_TIMEOUT_MS;
}

unsigned char CameraArucoVisible(void) {
    return CameraEstConnectee() && cameraData.etat == CAMERA_POSE_OK;
}

unsigned char CameraGetArucoRobot(float* x, float* y) {
    if (!CameraArucoVisible())
        return 0;
    *x = localisation.arucoDansRobot.x;
    *y = localisation.arucoDansRobot.y;
    return 1;
}

unsigned char CameraGetArucoTerrain(float* x, float* y) {
    float xr, yr;
    if (!CameraGetArucoRobot(&xr, &yr))
        return 0;
    float theta = robotState.angleRadianFromOdometry;
    *x = robotState.xPosFromOdometry + xr * cosf(theta) - yr * sinf(theta);
    *y = robotState.yPosFromOdometry + xr * sinf(theta) + yr * cosf(theta);
    return 1;
}
