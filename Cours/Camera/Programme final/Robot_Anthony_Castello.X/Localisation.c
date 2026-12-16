/*
 * File:   Localisation.c
 * Voir Localisation.h.
 */

#include <xc.h>
#include <math.h>
#include <stdio.h>
#include "Localisation.h"
#include "Camera.h"
#include "robot.h"
#include "timer.h"
#include "Toolbox.h"
#include "UART_Protocol.h"

/* ------------------------------------------------------------------------- */
/* A MESURER : position des ArUco sur le terrain (liens fixes Ar/T)           */
/* ------------------------------------------------------------------------- */
/* { id, x, y, z (m), cap (deg), inclinaison (deg), rotation (deg) }
 * Marqueur vertical : ex. collé sur un mur en x = 2 m, centre à 28 cm du sol, face tournée vers
 * l'origine du terrain (vers -x) : { 7, 2.00f, 0.50f, 0.28f, 180.0f, 0.0f, 0.0f }
 * Marqueur posé à plat (table Eurobot) : inclinaison -90, rotation 180, cap = direction vers laquelle
 * pointe le HAUT du marqueur imprimé.
 *
 * Table Eurobot (3 m x 2 m, origine dans un coin, x sur la longueur) : ArUco 4x4, ID 11 à 50 réservés
 * à l'aire de jeu. VALEURS DES EDITIONS PRECEDENTES (ID 20 à 23, 10 cm, posés à plat) :
 * A VERIFIER sur le plan officiel de l'édition en cours (position ET sens du haut de chaque marqueur),
 * et COTE_MARQUEUR des ID correspondants à régler côté caméra. */
#ifdef LOCALISATION_TABLE_TEST
LOCALISATION_TABLE_TEST
#else
static const ArucoTerrain arucosTerrain[] = {
    { 20, 0.600f, 1.400f, 0.0f, 90.0f, -90.0f, 180.0f },
    { 21, 2.400f, 1.400f, 0.0f, 90.0f, -90.0f, 180.0f },
    { 22, 0.600f, 0.600f, 0.0f, 90.0f, -90.0f, 180.0f },
    { 23, 2.400f, 0.600f, 0.0f, 90.0f, -90.0f, 180.0f },
};
#endif

#define NB_ARUCOS (sizeof(arucosTerrain) / sizeof(arucosTerrain[0]))

LocalisationAruco localisation;

static Transformation cameraDepuisRobot;      /* T(caméra <- robot) = (C/R)^-1 */
static Transformation terrainDepuisAruco[NB_ARUCOS];

/* Marqueur "de référence" : vertical, à l'endroit, face vers +x du terrain.
 * Axes du marqueur dans le terrain : x = +y_T, y = +z_T, z = +x_T -> q = (1/2, 1/2, 1/2, 1/2). */
static const Quaternion Q_ARUCO_REFERENCE = {0.5f, 0.5f, 0.5f, 0.5f};

void LocalisationInit(void) {
    unsigned int i;
    Transformation robotDepuisCamera;
    robotDepuisCamera.q = QuaternionDepuisYawPitchRoll(CAMERA_YAW_DEG, CAMERA_PITCH_DEG, CAMERA_ROLL_DEG);
    robotDepuisCamera.t.x = CAMERA_POS_X;
    robotDepuisCamera.t.y = CAMERA_POS_Y;
    robotDepuisCamera.t.z = CAMERA_POS_Z;
    cameraDepuisRobot = TransformationInverse(robotDepuisCamera);

    for (i = 0; i < NB_ARUCOS; i++) {
        const ArucoTerrain* a = &arucosTerrain[i];
        Quaternion pose = QuaternionDepuisYawPitchRoll(a->capDeg, a->inclinaisonDeg, a->rotationDeg);
        terrainDepuisAruco[i].q = QuaternionNormalise(QuaternionProduit(pose, Q_ARUCO_REFERENCE));
        terrainDepuisAruco[i].t.x = a->x;
        terrainDepuisAruco[i].t.y = a->y;
        terrainDepuisAruco[i].t.z = a->z;
    }
    localisation.etat = LOCALISATION_PAS_DE_POSE;
    localisation.relEtat = LOCALISATION_PAS_DE_POSE;
    localisation.id = 0xFFFF;
}

static int ChercherAruco(unsigned int id) {
    unsigned int i;
    for (i = 0; i < NB_ARUCOS; i++)
        if (arucosTerrain[i].id == (int) id)
            return (int) i;
    return -1;
}

static Transformation LireTransformation(const unsigned char* p, int index) {
    Transformation t;
    t.t.x = getFloatFromBytes(p, index);
    t.t.y = getFloatFromBytes(p, index + 4);
    t.t.z = getFloatFromBytes(p, index + 8);
    t.q.w = getFloatFromBytes(p, index + 12);
    t.q.x = getFloatFromBytes(p, index + 16);
    t.q.y = getFloatFromBytes(p, index + 20);
    t.q.z = getFloatFromBytes(p, index + 24);
    t.q = QuaternionNormalise(t.q);
    return t;
}

static float Scalaire(Vecteur3 a, Vecteur3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

/* Estimation "repère ArUco" : robot dans le repère au sol attaché au marqueur vu.
 * arucoDepuisRobot = T(ArUco <- robot), cameraDansAruco = position de la caméra dans le repère ArUco.
 * La verticale est l'axe z du robot (robot posé à plat). */
static void EstimerDansRepereAruco(Transformation arucoDepuisRobot, Vecteur3 cameraDansAruco) {
    Vecteur3 ex = {1.0f, 0.0f, 0.0f}, ey = {0.0f, 1.0f, 0.0f}, ez = {0.0f, 0.0f, 1.0f};
    Vecteur3 haut = QuaternionTourner(arucoDepuisRobot.q, ez);       /* verticale, dans le repère ArUco */
    Vecteur3 avantRobot = QuaternionTourner(arucoDepuisRobot.q, ex);
    /* Axe x au sol : la normale du marqueur s'il est plutôt vertical, sinon son "haut" (marqueur à plat). */
    Vecteur3 ref = (Abs(haut.z) < 0.7f) ? ez : ey;
    Vecteur3 f, l;
    float k = Scalaire(ref, haut), n;
    f.x = ref.x - k * haut.x;
    f.y = ref.y - k * haut.y;
    f.z = ref.z - k * haut.z;
    n = sqrtf(Scalaire(f, f));
    if (n < 1e-6f)
        return;
    f.x /= n;
    f.y /= n;
    f.z /= n;
    l.x = haut.y * f.z - haut.z * f.y; /* l = haut x f : vers la gauche de l'axe x */
    l.y = haut.z * f.x - haut.x * f.z;
    l.z = haut.x * f.y - haut.y * f.x;
    localisation.relX = Scalaire(arucoDepuisRobot.t, f);
    localisation.relY = Scalaire(arucoDepuisRobot.t, l);
    localisation.relTheta = atan2f(Scalaire(avantRobot, l), Scalaire(avantRobot, f));
    localisation.relCameraZ = Scalaire(cameraDansAruco, haut);
}

static void EcrireFloat(unsigned char* p, int index, float f) {
    unsigned char* o = (unsigned char*) &f;
    int k;
    for (k = 0; k < 4; k++)
        p[index + k] = o[k];
}

static void EnvoyerAuPC(void) {
    unsigned char p[LOCALISATION_TAILLE];
    p[0] = localisation.etat;
    p[1] = 0;
    p[2] = (unsigned char) (localisation.id & 0xFF);
    p[3] = (unsigned char) (localisation.id >> 8);
    EcrireFloat(p, 4, localisation.x);
    EcrireFloat(p, 8, localisation.y);
    EcrireFloat(p, 12, localisation.theta);
    EcrireFloat(p, 16, localisation.z);
    EcrireFloat(p, 20, localisation.inclinaisonDeg);
    EcrireFloat(p, 24, localisation.arucoDansRobot.x);
    EcrireFloat(p, 28, localisation.arucoDansRobot.y);
    EcrireFloat(p, 32, localisation.arucoDansRobot.z);
    EcrireFloat(p, 36, localisation.arucoX);
    EcrireFloat(p, 40, localisation.arucoY);
    EcrireFloat(p, 44, localisation.arucoCapDeg);
    EcrireFloat(p, 48, robotState.xPosFromOdometry);
    EcrireFloat(p, 52, robotState.yPosFromOdometry);
    EcrireFloat(p, 56, robotState.angleRadianFromOdometry);
    p[60] = localisation.relEtat;
    p[61] = p[62] = p[63] = 0;
    EcrireFloat(p, 64, localisation.relX);
    EcrireFloat(p, 68, localisation.relY);
    EcrireFloat(p, 72, localisation.relTheta);
    EcrireFloat(p, 76, localisation.cameraZ);
    EcrireFloat(p, 80, localisation.relCameraZ);
    UartEncodeAndSendMessage(LOCALISATION_ARUCO, LOCALISATION_TAILLE, p);
}

/* Ligne texte pour l'affichage sur la caméra (commande JeVois "robotpos"), en entiers :
 * mm et dixièmes de degré. 12 nombres : estimation table, odométrie, estimation repère ArUco. */
static void EnvoyerALaCamera(void) {
    char ligne[160];
    long dixiemes = (long) (RadianToDegree(localisation.theta) * 10.0f);
    long odoDixiemes = (long) (RadianToDegree(robotState.angleRadianFromOdometry) * 10.0f);
    long relDixiemes = (long) (RadianToDegree(localisation.relTheta) * 10.0f);
    sprintf(ligne, "robotpos %u %u %ld %ld %ld %ld %ld %ld %u %ld %ld %ld %ld %ld\n", (unsigned int) localisation.etat,
            localisation.id, (long) (localisation.x * 1000.0f), (long) (localisation.y * 1000.0f), dixiemes,
            (long) (robotState.xPosFromOdometry * 1000.0f), (long) (robotState.yPosFromOdometry * 1000.0f),
            odoDixiemes, (unsigned int) localisation.relEtat, (long) (localisation.relX * 1000.0f),
            (long) (localisation.relY * 1000.0f), relDixiemes, (long) (localisation.cameraZ * 1000.0f),
            (long) (localisation.relCameraZ * 1000.0f));
    CameraEnvoyerTexte(ligne);
}

void LocalisationTraiterChaine(const unsigned char* payload, int longueur) {
    unsigned char etatCamera, drapeaux;
    int indice;
    Transformation arucoDepuisCamera, terrainDepuisRobot, robotDepuisAruco;
    Vecteur3 axeX, axeZ, origine = {0.0f, 0.0f, 0.0f};

    if (longueur != CAMERA_TAILLE_CHAINE)
        return;
    etatCamera = payload[0];
    drapeaux = payload[1];
    localisation.id = (unsigned int) payload[2] | ((unsigned int) payload[3] << 8);
    localisation.timestamp = timestamp;
    localisation.nouvelle = 1;

    indice = ChercherAruco(localisation.id);
    if (etatCamera != CAMERA_POSE_OK)
        localisation.etat = LOCALISATION_PAS_DE_POSE;
    else if (drapeaux & 0x02)
        localisation.etat = LOCALISATION_AMBIGUE;
    else if (indice < 0)
        localisation.etat = LOCALISATION_ARUCO_INCONNU;
    else
        localisation.etat = LOCALISATION_OK;

    /* Calculs valables même si l'ArUco est absent de la table : l'ArUco vu depuis le centre du robot,
     * et l'estimation "repère ArUco" (robot par rapport au marqueur). */
    if (etatCamera == CAMERA_POSE_OK) {
        Transformation cameraDepuisAruco = LireTransformation(payload, 4);  /* Ar/C */
        robotDepuisAruco = TransformationComposer(TransformationInverse(cameraDepuisRobot), cameraDepuisAruco);
        localisation.arucoDansRobot = robotDepuisAruco.t;
        {
            Transformation arucoDepuisCamera2 = LireTransformation(payload, 32);    /* C/Ar */
            EstimerDansRepereAruco(TransformationComposer(arucoDepuisCamera2, cameraDepuisRobot), arucoDepuisCamera2.t);
        }
        localisation.relEtat = (drapeaux & 0x02) ? LOCALISATION_AMBIGUE : LOCALISATION_OK;
    } else
        localisation.relEtat = LOCALISATION_PAS_DE_POSE;

    if (localisation.etat == LOCALISATION_OK) {
        /* Chaînage complet, en 3D, puis projection au dernier moment. */
        arucoDepuisCamera = LireTransformation(payload, 32);                /* C/Ar */
        terrainDepuisRobot = TransformationComposer(terrainDepuisAruco[indice],
                TransformationComposer(arucoDepuisCamera, cameraDepuisRobot));

        origine = terrainDepuisRobot.t;
        {
            Vecteur3 ex = {1.0f, 0.0f, 0.0f}, ez = {0.0f, 0.0f, 1.0f};
            axeX = QuaternionTourner(terrainDepuisRobot.q, ex);
            axeZ = QuaternionTourner(terrainDepuisRobot.q, ez);
        }
        localisation.x = origine.x;
        localisation.y = origine.y;
        localisation.theta = atan2f(axeX.y, axeX.x);
        localisation.z = origine.z;
        /* Hauteur de la caméra : terrain <- ArUco <- caméra, sans utiliser le montage C/R. */
        localisation.cameraZ = TransformationComposer(terrainDepuisAruco[indice], arucoDepuisCamera).t.z;
        localisation.inclinaisonDeg = RadianToDegree(acosf(LimitToInterval(axeZ.z, -1.0f, 1.0f)));
        localisation.arucoX = arucosTerrain[indice].x;
        localisation.arucoY = arucosTerrain[indice].y;
        localisation.arucoCapDeg = arucosTerrain[indice].capDeg;

        if (Abs(localisation.z) > LOCALISATION_Z_MAX_M || localisation.inclinaisonDeg > LOCALISATION_INCLINAISON_MAX)
            localisation.etat = LOCALISATION_INCOHERENT;
#if LOCALISATION_VERIFIER_TERRAIN
        /* Hors du terrain : typiquement un cap d'ArUco faux dans la table (robot calculé derrière le mur). */
        if (localisation.x < TERRAIN_X_MIN || localisation.x > TERRAIN_X_MAX ||
                localisation.y < TERRAIN_Y_MIN || localisation.y > TERRAIN_Y_MAX)
            localisation.etat = LOCALISATION_INCOHERENT;
#endif

#if LOCALISATION_RECALAGE_ODOMETRIE
        if (localisation.etat == LOCALISATION_OK) {
            __builtin_disi(0x3FFF); /* l'odométrie est mise à jour sous interruption */
            robotState.xPosFromOdometry = robotState.xPosFromOdometry_1 = localisation.x;
            robotState.yPosFromOdometry = robotState.yPosFromOdometry_1 = localisation.y;
            robotState.angleRadianFromOdometry = robotState.angleRadianFromOdometry_1 = localisation.theta;
            __builtin_disi(0x0000);
        }
#endif
    }

    EnvoyerAuPC();
    EnvoyerALaCamera();
}

unsigned char LocalisationRelativeEstValide(void) {
    return localisation.relEtat == LOCALISATION_OK && (timestamp - localisation.timestamp) < LOCALISATION_VALIDITE_MS;
}

unsigned char LocalisationEstValide(void) {
    return localisation.etat == LOCALISATION_OK && (timestamp - localisation.timestamp) < LOCALISATION_VALIDITE_MS;
}
