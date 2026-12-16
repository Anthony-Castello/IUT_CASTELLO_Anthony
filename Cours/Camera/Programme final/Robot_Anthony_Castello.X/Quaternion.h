/*
 * File:   Quaternion.h
 * Quaternions et transformations rigides pour le chaînage de repères.
 *
 * Quaternion unitaire q = w + x i + y j + z k (rotation).
 * Transformation T(A <- B) = (q, t) : P_A = q * P_B * conj(q) + t
 *   q : orientation du repère B dans le repère A
 *   t : origine du repère B dans le repère A (m)
 * Composition : T(A <- C) = T(A <- B) * T(B <- C)
 */

#ifndef QUATERNION_H
#define	QUATERNION_H

typedef struct {
    float w, x, y, z;
} Quaternion;

typedef struct {
    float x, y, z;
} Vecteur3;

typedef struct {
    Quaternion q;
    Vecteur3 t;
} Transformation;

Quaternion QuaternionIdentite(void);
Quaternion QuaternionProduit(Quaternion a, Quaternion b);      /* a * b : applique b puis a */
Quaternion QuaternionConjugue(Quaternion q);
Quaternion QuaternionNormalise(Quaternion q);                  /* norme 1, w >= 0 */
Vecteur3 QuaternionTourner(Quaternion q, Vecteur3 v);         /* q * v * conj(q) */

/* Rz(yaw) * Ry(pitch) * Rx(roll), angles en degrés, repère robotique (x devant, y gauche, z haut). */
Quaternion QuaternionDepuisYawPitchRoll(float yawDeg, float pitchDeg, float rollDeg);

Transformation TransformationComposer(Transformation a, Transformation b); /* a * b */
Transformation TransformationInverse(Transformation a);
Vecteur3 TransformationAppliquer(Transformation a, Vecteur3 p);

#endif	/* QUATERNION_H */
