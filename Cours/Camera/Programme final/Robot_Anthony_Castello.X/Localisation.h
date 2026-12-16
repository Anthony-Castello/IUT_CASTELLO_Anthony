/*
 * File:   Localisation.h
 * Position du robot sur le terrain par chaînage de quaternions :
 *
 *   T(terrain <- robot) = T(terrain <- ArUco) * T(ArUco <- caméra) * T(robot <- caméra)^-1
 *                          fixe (table)        trame 0x0094 "C/Ar"   fixe (montage caméra)
 *
 * puis projection au dernier moment en (x, y, theta).
 *
 * Deux estimations sont calculées à chaque trame caméra :
 *   1. "table Eurobot" : position sur le terrain, si l'ArUco vu est dans la table (Localisation.c) ;
 *   2. "repère ArUco"  : position par rapport à l'ArUco vu, TOUJOURS calculée (même s'il n'est pas dans
 *      la table). C'est exactement ce que donnerait la table avec ce marqueur placé à l'origine du terrain :
 *        - marqueur vertical : comme { id, 0, 0, z, cap 0, inclinaison 0, rotation 0 }
 *          x = distance devant la face du marqueur ; y = décalage sur le côté (> 0 : à gauche pour quelqu'un
 *          dos au marqueur, qui regarde le terrain) ; theta = 180 deg quand le robot regarde le marqueur de face ;
 *        - marqueur posé à plat : comme { id, 0, 0, 0, cap 0, inclinaison -90, rotation 180 }
 *          x est dirigé vers le haut du marqueur (le côté du haut de l'image imprimée).
 *
 * Repères :
 *   terrain : x, y au sol, z vers le haut
 *   robot   : x devant, y à gauche, z vers le haut, origine au centre du robot (milieu de l'axe des roues, au sol)
 *   caméra  : x devant (axe optique), y à gauche, z vers le haut (repère "robotique" envoyé par la caméra)
 *   ArUco   : x droite du marqueur, y haut du marqueur, z sort du marqueur
 */

#ifndef LOCALISATION_H
#define	LOCALISATION_H

#include "Quaternion.h"

/* ------------------------------------------------------------------------- */
/* A MESURER : montage de la caméra sur le robot (lien fixe C/R)              */
/* ------------------------------------------------------------------------- */

/* Position du centre optique de la caméra dans le repère robot (m). */
#ifndef CAMERA_POS_X
#define CAMERA_POS_X 0.14f   /* devant le centre du robot (mesuré : 14 cm) */
#endif
#ifndef CAMERA_POS_Y
#define CAMERA_POS_Y -0.01f  /* à gauche (> 0) / à droite (< 0) : 1 cm vers la droite (photo) */
#endif
#ifndef CAMERA_POS_Z
#define CAMERA_POS_Z 0.215f  /* hauteur de l'objectif au-dessus du sol (mesurée par la caméra sur ArUco 23 : 21,5 cm) */
#endif

/* Orientation de la caméra par rapport au robot (degrés), appliquée dans l'ordre yaw, pitch, roll :
 *   yaw   > 0 : caméra tournée vers la gauche
 *   pitch > 0 : caméra inclinée vers le BAS
 *   roll  > 0 : caméra penchée vers la droite (son côté droit descend)
 * Tout à 0 : caméra horizontale, qui regarde droit devant le robot. */
#ifndef CAMERA_YAW_DEG
#define CAMERA_YAW_DEG   0.0f
#endif
#ifndef CAMERA_PITCH_DEG
#define CAMERA_PITCH_DEG 31.0f  /* caméra inclinée de ~31° vers le sol (mesuré sur ArUco 23 posé à plat) */
#endif
#ifndef CAMERA_ROLL_DEG
#define CAMERA_ROLL_DEG  0.0f
#endif

/* Position des ArUco sur le terrain (liens fixes Ar/T) : voir la table dans Localisation.c. */

/* ------------------------------------------------------------------------- */
/* Options                                                                    */
/* ------------------------------------------------------------------------- */

/* 1 : remplace l'odométrie par la position ArUco à chaque mesure valide.
 * ATTENTION : l'odométrie et le ghost sont alors exprimés dans le repère du terrain.
 * 0 : la position ArUco est seulement calculée et envoyée (PC + caméra). */
#ifndef LOCALISATION_RECALAGE_ODOMETRIE
#define LOCALISATION_RECALAGE_ODOMETRIE 0
#endif

/* Contrôle de cohérence : le robot doit être au sol, à plat et (si activé) dans le terrain.
 * Sinon, les constantes (montage caméra ou table ArUco) sont probablement fausses
 * -> état INCOHERENT (la position reste calculée et envoyée, pour le diagnostic). */
#ifndef LOCALISATION_VERIFIER_TERRAIN
#define LOCALISATION_VERIFIER_TERRAIN 0   /* 1 : vérifier que le robot est dans les limites ci-dessous */
#endif
#ifndef TERRAIN_X_MIN
#define TERRAIN_X_MIN -1.0f   /* m */
#endif
#ifndef TERRAIN_X_MAX
#define TERRAIN_X_MAX 3.0f   /* m */
#endif
#ifndef TERRAIN_Y_MIN
#define TERRAIN_Y_MIN -1.5f   /* m */
#endif
#ifndef TERRAIN_Y_MAX
#define TERRAIN_Y_MAX 1.5f   /* m */
#endif
#define LOCALISATION_Z_MAX_M           0.10f
#define LOCALISATION_INCLINAISON_MAX   10.0f

/* Une position est "récente" pendant ce délai (ms). */
#define LOCALISATION_VALIDITE_MS 300

/* Trame vers le PC */
#define LOCALISATION_ARUCO 0x00A0
#define LOCALISATION_TAILLE 84

/* États (estimation "table Eurobot" ; l'estimation "repère ArUco" utilise OK, AMBIGUE ou PAS_DE_POSE) */
#define LOCALISATION_OK             0
#define LOCALISATION_ARUCO_INCONNU  1   /* ID absent de la table */
#define LOCALISATION_AMBIGUE        2   /* orientation ambiguë : non utilisée */
#define LOCALISATION_PAS_DE_POSE    3   /* caméra : pas de marqueur / pas de calibration */
#define LOCALISATION_INCOHERENT     4   /* calcul fait, mais robot hors du sol ou penché */

typedef struct {
    int id;
    float x, y, z;          /* centre du marqueur sur le terrain (m) */
    float capDeg;           /* direction vers laquelle regarde la face du marqueur (0 = vers +x terrain) */
    float inclinaisonDeg;   /* 0 = marqueur vertical ; -90 = posé à plat, face vers le haut */
    float rotationDeg;      /* rotation du marqueur dans son plan (0 = à l'endroit)
                             * Marqueur posé à plat : inclinaison -90 et rotation 180 ; le cap est alors
                             * la direction vers laquelle pointe le HAUT du marqueur imprimé. */
} ArucoTerrain;

typedef struct {
    unsigned char etat;         /* estimation "table Eurobot" */
    unsigned int id;
    float x, y, theta;          /* robot sur le terrain (m, rad) */
    unsigned char relEtat;      /* estimation "repère ArUco" : OK, AMBIGUE (calculée mais peu fiable) ou PAS_DE_POSE */
    float relX, relY, relTheta; /* robot dans le repère au sol de l'ArUco vu (m, rad) */
    float cameraZ;              /* hauteur de la caméra au-dessus du sol du terrain (estimation table) */
    float relCameraZ;           /* hauteur de la caméra au-dessus du centre de l'ArUco (estimation repère ArUco) */
    float z, inclinaisonDeg;    /* contrôles : doivent rester proches de 0 */
    Vecteur3 arucoDansRobot;    /* ArUco vu depuis le centre du robot (m) */
    float arucoX, arucoY, arucoCapDeg; /* ArUco utilisé, d'après la table */
    unsigned long timestamp;
    unsigned char nouvelle;     /* 1 à chaque mesure, à remettre à 0 par l'utilisateur */
} LocalisationAruco;

extern LocalisationAruco localisation;

void LocalisationInit(void);
/* Appelée par Camera.c à chaque trame 0x0094 (60 octets). */
void LocalisationTraiterChaine(const unsigned char* payload, int longueur);
/* Position "table Eurobot" valide (état OK) et récente. */
unsigned char LocalisationEstValide(void);
/* Position "repère ArUco" valide (état OK) et récente. */
unsigned char LocalisationRelativeEstValide(void);

#endif	/* LOCALISATION_H */
