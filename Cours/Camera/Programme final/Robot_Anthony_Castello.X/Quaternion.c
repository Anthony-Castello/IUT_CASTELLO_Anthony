/*
 * File:   Quaternion.c
 * Voir Quaternion.h.
 */

#include <math.h>
#include "Quaternion.h"

#define DEG_VERS_RAD (3.14159265358979f / 180.0f)

Quaternion QuaternionIdentite(void) {
    Quaternion q = {1.0f, 0.0f, 0.0f, 0.0f};
    return q;
}

Quaternion QuaternionProduit(Quaternion a, Quaternion b) {
    Quaternion r;
    r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    r.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    r.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    r.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return r;
}

Quaternion QuaternionConjugue(Quaternion q) {
    Quaternion r = {q.w, -q.x, -q.y, -q.z};
    return r;
}

Quaternion QuaternionNormalise(Quaternion q) {
    float n = sqrtf(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    if (n < 1e-9f)
        return QuaternionIdentite();
    if (q.w < 0.0f)
        n = -n; /* q et -q : même rotation, on garde w >= 0 */
    q.w /= n;
    q.x /= n;
    q.y /= n;
    q.z /= n;
    return q;
}

/* v' = v + w*t + u x t, avec u = (x, y, z) et t = 2 * (u x v) */
Vecteur3 QuaternionTourner(Quaternion q, Vecteur3 v) {
    Vecteur3 t, r;
    t.x = 2.0f * (q.y * v.z - q.z * v.y);
    t.y = 2.0f * (q.z * v.x - q.x * v.z);
    t.z = 2.0f * (q.x * v.y - q.y * v.x);
    r.x = v.x + q.w * t.x + (q.y * t.z - q.z * t.y);
    r.y = v.y + q.w * t.y + (q.z * t.x - q.x * t.z);
    r.z = v.z + q.w * t.z + (q.x * t.y - q.y * t.x);
    return r;
}

static Quaternion QuaternionAxe(float angleDeg, int axe) {
    float demi = 0.5f * angleDeg * DEG_VERS_RAD;
    Quaternion q = {cosf(demi), 0.0f, 0.0f, 0.0f};
    float s = sinf(demi);
    if (axe == 0) q.x = s;
    else if (axe == 1) q.y = s;
    else q.z = s;
    return q;
}

Quaternion QuaternionDepuisYawPitchRoll(float yawDeg, float pitchDeg, float rollDeg) {
    Quaternion q = QuaternionProduit(QuaternionAxe(yawDeg, 2), QuaternionAxe(pitchDeg, 1));
    return QuaternionNormalise(QuaternionProduit(q, QuaternionAxe(rollDeg, 0)));
}

Transformation TransformationComposer(Transformation a, Transformation b) {
    Transformation r;
    Vecteur3 bt = QuaternionTourner(a.q, b.t);
    r.q = QuaternionNormalise(QuaternionProduit(a.q, b.q));
    r.t.x = bt.x + a.t.x;
    r.t.y = bt.y + a.t.y;
    r.t.z = bt.z + a.t.z;
    return r;
}

Transformation TransformationInverse(Transformation a) {
    Transformation r;
    Vecteur3 t;
    r.q = QuaternionConjugue(a.q);
    t = QuaternionTourner(r.q, a.t);
    r.t.x = -t.x;
    r.t.y = -t.y;
    r.t.z = -t.z;
    r.q = QuaternionNormalise(r.q);
    return r;
}

Vecteur3 TransformationAppliquer(Transformation a, Vecteur3 p) {
    Vecteur3 r = QuaternionTourner(a.q, p);
    r.x += a.t.x;
    r.y += a.t.y;
    r.z += a.t.z;
    return r;
}
