/*
 * File:   IO.c
 */

#include <xc.h>
#include "IO.h"

void InitIO() {
    //****************************************************************************************************/
    // Declaration des pin Analogiques
    //****************************************************************************************************/
    ANSELA = 0; //Desactivation de toutes entree analogique
    ANSELB = 0; //Desactivation de toutes entree analogique
    ANSELD = 0; //Desactivation de toutes entree analogique
    ANSELC = 0; //Desactivation de toutes entree analogique
    ANSELE = 0; //Desactivation de toutes entree analogique
    ANSELG = 0; //Desactivation de toutes entree analogique

    // Configuration des sorties

    //******* LED ***************************
    _TRISJ6 = 0; // LED Blanche 1
    _TRISJ5 = 0; // LED Bleue 1
    _TRISJ4 = 0; // LED Orange 1
    _TRISJ11 = 0; // LED Rouge
    _TRISH10 = 0; // LED Verte 
    _TRISK15 = 0; // LED Orange 2
    _TRISH3 = 0; // LED Verte 2
    _TRISA10 = 0; // LED Rouge 2
    _TRISA9 = 0; // LED Bleue 2
    _TRISA0 = 0; // LED Blanche 2
    _TRISJ10 = 0; //PWM_EN
    _TRISH0 = 1; // INTER1 (entrée)
    _TRISH1 = 1; // INTER2 (entrée)
    _TRISH2 = 1; // INTER3 (entrée)

    //******************** QEI *****************
    _QEA2R = 97; // QEI2 A <- RP97 (MOTORB Encoder A)
    _QEB2R = 113; // QEI2 B <- RP113 (MOTORB Encoder B)
    _QEA1R = 126; // QEI1 A <- RP126 (MOTORA Encoder A)
    _QEB1R = 124; // QEI1 B <- RPI124 (MOTORA Encoder B)



    /****************************************************************************************************/
    // Gestion des pin remappables
    /****************************************************************************************************/
    UnlockIO(); // On unlock les registres d'entrées/sorties, ainsi que les registres des PPS

    //Assignation des remappable pins
    _U1RXR = 18; // Connecteur UART2 de la carte (PC), RX = RPI18 ; ancien commentaire : Remappe la RP... sur l?éentre Rx1
    _RP98R = 0b00001; // Connecteur UART2 de la carte (PC), TX = RP98

    LockIO(); // On lock les registres d'entrées/sorties, ainsi que les registres des PPS
}

void LockIO() {
    asm volatile ("mov #OSCCON,w1 \n"
            "mov #0x46, w2 \n"
            "mov #0x57, w3 \n"
            "mov.b w2,[w1] \n"
            "mov.b w3,[w1] \n"
            "bset OSCCON, #6":: : "w1", "w2", "w3");
}

void UnlockIO() {
    asm volatile ("mov #OSCCON,w1 \n"
            "mov #0x46, w2 \n"
            "mov #0x57, w3 \n"
            "mov.b w2,[w1] \n"
            "mov.b w3,[w1] \n"
            "bclr OSCCON, #6":: : "w1", "w2", "w3");
}