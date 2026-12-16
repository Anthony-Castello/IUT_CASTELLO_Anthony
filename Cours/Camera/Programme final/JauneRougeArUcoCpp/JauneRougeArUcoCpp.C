// JauneRougeArUcoCpp - module JeVoisPro pour GREY 1280x720 + YUYV 1920x1080.
//
// Sortie UART vers le robot (dsPIC) : trames binaires au format du protocole du robot
// (voir TrameRobot.H), envoyées toutes les 100 ms :
//   0x0090 CAMERA_ARUCO    : marqueur suivi (ou "aucun marqueur") + pose en cm
//   0x0091 CAMERA_COULEURS : nombre d'objets rouges/jaunes + position au sol du plus proche
//   0x0092 CAMERA_ARUCO_AXES : axes x, y, z du marqueur exprimés dans le repère caméra
//   0x0093 CAMERA_VECTEUR  : position et vecteur directeur de la caméra dans le repère du marqueur
//   0x0094 CAMERA_CHAINE   : liens Ar/C et C/Ar (translation en m + quaternion) pour le chaînage
// En retour, le robot envoie sa position calculée par chaînage de quaternions (commande texte "robotpos"),
// affichée en bas de l'image.
// Le port série doit être activé : "setpar serout Hard" (fait par script.cfg).
//
// Repères utilisés :
//   caméra   : X vers la droite de l'image, Y vers le bas, Z devant (axe optique)
//   marqueur : x vers la droite du marqueur, y vers le haut, z sort du marqueur vers l'observateur
// Les mêmes données sont écrites dans le terminal (LINFO : console JeVois-Pro et sortie de jevoispro-daemon).

#include "TrameRobot.H"

#include <jevois/Core/Engine.H>
#include <jevois/Core/Module.H>
#include <jevois/Image/RawImageOps.H>
#include <jevois/Util/Async.H>
#include <jevoisbase/Components/ArUco/ArUco.H>
#ifdef JEVOIS_PRO
#include <jevois/GPU/GUIhelper.H>
#endif

#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <iomanip>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
using Horloge = std::chrono::steady_clock;
using Coins = std::vector<cv::Point2f>;

constexpr double COTE_MARQUEUR_MM = 29.0; // côté du carré noir, mesuré à la règle

// Côté du carré noir selon l'ID (mm) : la distance calculée est proportionnelle à cette valeur.
double coteMarqueurMm(int id)
{
  if (id >= 20 && id <= 23) return 100.0; // marqueurs de la table Eurobot (éditions précédentes) : A VERIFIER
  if (id >= 1 && id <= 10) return 70.0;   // balises des robots Eurobot (tag de 7 cm) : A VERIFIER
  return COTE_MARQUEUR_MM;                // nos marqueurs de test
}
constexpr int ID_ARUCO_CIBLE = -1; // -1 : tous les ID. Sinon, ID suivi sur l'UART.
constexpr unsigned INTERVALLE_PLEIN_CADRE = 6;
constexpr auto PERIODE_ENVOI = std::chrono::milliseconds(100);

// Binaire : trames pour le robot (mode normal).
// Texte : anciennes lignes lisibles, pour déboguer avec un terminal série.
// Les2 : les deux mélangés ; le décodeur du robot ignore le texte (jamais d'octet 0xFE en UTF-8).
enum class ModeUart { Binaire, Texte, Les2 };
constexpr ModeUart MODE_UART = ModeUart::Binaire;

// Messages lisibles dans le terminal (LINFO). Plus lent que l'UART pour rester lisible.
constexpr bool MESSAGES_TERMINAL = true;
constexpr auto PERIODE_TERMINAL = std::chrono::milliseconds(500);

// Longueur des axes dessinés, en multiple du côté du marqueur.
constexpr double LONGUEUR_AXES = 1.0;

// Un marqueur plan a deux orientations possibles (solutions IPPE). Si l'erreur de reprojection de la
// seconde est inférieure à SEUIL_AMBIGUITE fois celle de la meilleure (avec un plancher de BRUIT_COINS_PX),
// l'orientation est signalée ambiguë et on garde la solution la plus proche de l'image précédente.
// La distance n'est pas concernée : les deux solutions ont presque la même position.
constexpr double SEUIL_AMBIGUITE = 3.0;
constexpr double BRUIT_COINS_PX = 0.1;
constexpr auto MEMOIRE_ORIENTATION = std::chrono::milliseconds(1000);

// Les angles roll / pitch / yaw moyens s'affichent en vert sous ce seuil (caméra alignée sur le marqueur).
constexpr double SEUIL_ALIGNEMENT_DEG = 1.0;

std::array<cv::Point2f, 4> const POINTS_IMAGE {{
  {0.0388F, 0.7572F}, {0.4573F, 0.9583F}, {0.4747F, 0.6756F}, {0.2624F, 0.6339F}
}};
std::array<cv::Point2f, 4> const POINTS_SOL {{
  {-0.25F, 0.50F}, {0.25F, 0.50F}, {0.25F, 1.50F}, {-0.25F, 1.50F}
}};
std::array<char const *, 2> const NOMS {{ "ROUGE", "JAUNE" }};
std::array<cv::Scalar, 2> const TEINTES {{ {0, 0, 255}, {0, 255, 255} }};

// Pose d'un marqueur : passe du repère du marqueur au repère de la caméra (P_cam = R * P_marqueur + t).
struct Pose
{
  cv::Vec3d rotation;    // vecteur de Rodrigues
  cv::Vec3d translation; // mm : origine du marqueur dans le repère caméra
  cv::Matx33d R;
  bool ambigue = false;   // orientation (axes, vecteur caméra) peu fiable
  double erreurPx = 0.0;  // erreur de reprojection de la solution retenue

  cv::Vec3d origineCm() const { return translation * 0.1; }
  double distanceCm() const { return cv::norm(translation) * 0.1; }
  // Axe 0 = x, 1 = y, 2 = z du marqueur, vecteur unitaire dans le repère caméra.
  cv::Vec3d axe(int i) const { return {R(0, i), R(1, i), R(2, i)}; }
};

double enDegres(double radians) { return radians * (180.0 / CV_PI); }

// Pour l'affichage à 0,1 près : évite "-0.0".
double sansMoinsZero(double v) { return std::abs(v) < 0.05 ? 0.0 : v; }

// Quaternion unitaire de rotation q = w + x i + y j + z k.
struct Quaternion
{
  double w = 1, x = 0, y = 0, z = 0;

  // Depuis un vecteur de Rodrigues (axe * angle), comme rvec renvoyé par solvePnP.
  static Quaternion depuisRodrigues(cv::Vec3d const & r)
  {
    double const angle = cv::norm(r);
    if (angle < 1e-12) return {};
    double const s = std::sin(angle / 2) / angle;
    return Quaternion{std::cos(angle / 2), r[0] * s, r[1] * s, r[2] * s}.canonique();
  }

  Quaternion conjugue() const { return {w, -x, -y, -z}; }

  // Composition : (a * b) applique b puis a.
  Quaternion operator*(Quaternion const & b) const
  {
    return {w * b.w - x * b.x - y * b.y - z * b.z,
            w * b.x + x * b.w + y * b.z - z * b.y,
            w * b.y - x * b.z + y * b.w + z * b.x,
            w * b.z + x * b.y - y * b.x + z * b.w};
  }

  double scalaire(Quaternion const & b) const { return w * b.w + x * b.x + y * b.y + z * b.z; }

  Quaternion normalise() const
  {
    double const n = std::sqrt(scalaire(*this));
    return n > 0 ? Quaternion{w / n, x / n, y / n, z / n} : Quaternion{};
  }

  // Applique la rotation au vecteur v : q * v * conj(q).
  cv::Vec3d tourner(cv::Vec3d const & v) const
  {
    cv::Vec3d const u(x, y, z);
    cv::Vec3d const t = 2.0 * u.cross(v);
    return v + w * t + u.cross(t);
  }

  // q et -q sont la même rotation : on garde w >= 0.
  Quaternion canonique() const { return w < 0 ? Quaternion{-w, -x, -y, -z} : *this; }

  // Angles d'Euler (deg) pour la séquence Ry(yaw) * Rx(pitch) * Rz(roll), axes de la caméra
  // (x droite, y bas, z devant). Renvoie (roll, pitch, yaw).
  cv::Vec3d euler() const
  {
    double const yaw = std::atan2(2 * (x * z + w * y), 1 - 2 * (x * x + y * y));
    double const pitch = std::asin(std::clamp(2 * (w * x - y * z), -1.0, 1.0));
    double const roll = std::atan2(2 * (x * y + w * z), 1 - 2 * (x * x + z * z));
    return {enDegres(roll), enDegres(pitch), enDegres(yaw)};
  }
};

// Transformation rigide d'un repère source vers un repère destination :
//   P_destination = q.tourner(P_source) + t
// q : orientation du repère source dans le repère destination ; t : origine du repère source dans le repère
// destination. Les transformations se chaînent par composition, comme sur le schéma :
//   T(terrain <- robot) = T(terrain <- aruco) * T(aruco <- camera) * T(camera <- robot)
struct Transformation
{
  Quaternion q;
  cv::Vec3d t;

  cv::Vec3d appliquer(cv::Vec3d const & p) const { return q.tourner(p) + t; }

  // (A * B) applique B puis A : si B = T(b <- c) et A = T(a <- b), alors A * B = T(a <- c).
  Transformation operator*(Transformation const & b) const
  {
    return {(q * b.q).normalise().canonique(), q.tourner(b.t) + t};
  }

  Transformation inverse() const
  {
    Quaternion const qi = q.conjugue();
    return {qi.canonique(), -qi.tourner(t)};
  }
};

// Moyenne de quaternions proches (méthode du vecteur moyen renormalisé, après alignement des signes).
Quaternion moyenneQuaternions(std::vector<Quaternion> const & liste)
{
  if (liste.empty()) return {};
  Quaternion somme{0, 0, 0, 0};
  for (auto q : liste)
  {
    if (q.scalaire(liste.front()) < 0) q = {-q.w, -q.x, -q.y, -q.z};
    somme = {somme.w + q.w, somme.x + q.x, somme.y + q.y, somme.z + q.z};
  }
  return somme.normalise().canonique();
}

// La caméra vue depuis un marqueur : sa position et son axe optique dans le repère du marqueur.
struct VueCamera
{
  cv::Vec3d position;  // cm
  cv::Vec3d direction; // vecteur directeur unitaire de l'axe optique
  double distance;     // cm
  double azimut;       // deg : > 0 si la caméra regarde vers la droite du marqueur (+x)
  double elevation;    // deg : > 0 si la caméra regarde vers le haut du marqueur (+y)
  double incidence;    // deg : angle entre l'axe optique et la normale du marqueur (0 = de face)
  std::optional<cv::Vec2d> pointVise; // cm : point du plan du marqueur sur l'axe optique

  // Orientation de la caméra par rapport à la position "de face" (axe optique perpendiculaire au marqueur,
  // bord haut de l'image parallèle à l'axe x du marqueur), calculée en quaternion puis convertie en angles
  // d'Euler. Rotations dans l'ordre yaw, puis pitch, puis roll, autour des axes de la caméra :
  Quaternion orientation;
  double yaw;   // deg, autour de l'axe vertical : > 0 si la caméra tourne vers la droite (= azimut)
  double pitch; // deg, autour de l'axe horizontal : > 0 si la caméra lève le nez (= élévation)
  double roll;  // deg, autour de l'axe optique : > 0 si la caméra penche à droite (côté droit vers le bas)

  explicit VueCamera(Pose const & pose)
  {
    cv::Matx33d const Rt = pose.R.t();
    position = -(Rt * pose.origineCm());
    direction = Rt * cv::Vec3d(0, 0, 1);
    distance = pose.distanceCm();
    auto const & d = direction;
    azimut = enDegres(std::atan2(d[0], -d[2]));
    elevation = enDegres(std::atan2(d[1], std::hypot(d[0], d[2])));
    incidence = enDegres(std::acos(std::clamp(-d[2], -1.0, 1.0)));
    // q_pose : rotation marqueur -> caméra (rvec de solvePnP). Sa conjuguée donne la caméra dans le repère
    // du marqueur. La caméra "de face" a pour axes x, -y, -z du marqueur : demi-tour autour de x,
    // quaternion (0, 1, 0, 0). Orientation relative : q = conj(q_face) * conj(q_pose).
    Quaternion const qPose = Quaternion::depuisRodrigues(pose.rotation);
    Quaternion const qFace{0, 1, 0, 0};
    orientation = (qFace.conjugue() * qPose.conjugue()).normalise().canonique();
    cv::Vec3d const angles = orientation.euler();
    roll = angles[0];
    pitch = angles[1];
    yaw = angles[2];
    if (d[2] < -1e-6)
    {
      double const s = -position[2] / d[2];
      pointVise = cv::Vec2d(position[0] + s * d[0], position[1] + s * d[1]);
    }
  }
};

struct Marqueurs
{
  std::vector<int> ids;
  std::vector<Coins> coins;
  std::vector<std::optional<Pose>> poses; // vide si pas de calibration ou pose impossible
  bool pleinCadre = true;
};

struct Objet
{
  std::size_t couleur;
  cv::Point2f debut, fin, pied;
  std::string label, coordonnees;
};

// Point au sol en mètres : x vers la droite de la caméra, z devant.
struct PointSol
{
  double x, z;
  double distance() const { return std::hypot(x, z); }
};

struct Couleurs
{
  std::array<int, 2> nombres {};
  std::vector<Objet> objets;
  std::array<std::optional<PointSol>, 2> plusProche; // par couleur, objet entier dans l'image
  std::optional<cv::Vec3b> hsvCentre;
};

struct Resultats
{
  Marqueurs marqueurs;
  Couleurs couleurs;
  cv::Size repere;
};

std::ostringstream texteNumerique(int precision)
{
  std::ostringstream texte;
  texte.imbue(std::locale::classic());
  texte << std::fixed << std::setprecision(precision);
  return texte;
}

cv::Size tailleCouleurs(cv::Size taille)
{
  double const facteur = std::min({1.0, 640.0 / taille.width, 480.0 / taille.height});
  return {cvRound(taille.width * facteur), cvRound(taille.height * facteur)};
}
} // namespace

class JauneRougeArUcoCpp : public jevois::Module
{
public:
  explicit JauneRougeArUcoCpp(std::string const & instance) : jevois::Module(instance)
  {
    itsArUco = addSubComponent<ArUco>("aruco");
    itsArUco->markerlen::set(float(COTE_MARQUEUR_MM));
    cv::Mat const homographie = cv::getPerspectiveTransform(POINTS_IMAGE.data(), POINTS_SOL.data());
    if (!cv::checkRange(homographie) || std::abs(cv::determinant(homographie)) < 1e-12)
      throw std::runtime_error("Homographie sol invalide");
    homographie.copyTo(itsHomographie);
    for (auto const & p : POINTS_IMAGE)
      itsDenomReference += (itsHomographie(2, 0) * p.x + itsHomographie(2, 1) * p.y + itsHomographie(2, 2)) / 4.0;
    itsMargeHorizon = std::max(1e-9, 0.02 * std::hypot(itsHomographie(2, 0), itsHomographie(2, 1)));
  }

  void process(jevois::InputFrame && inframe) override
  {
    auto const debut = Horloge::now();
    auto const resultats = traiter(inframe, false);
    envoyer(resultats, debut);
  }

  void process(jevois::InputFrame && inframe, jevois::OutputFrame && outframe) override
  {
    auto const debut = Horloge::now();
    auto const resultats = traiter(inframe, true);
    envoyer(resultats, debut);
    cv::Mat image = jevois::rawimage::convertToCvBGR(inframe.get());
    if (image.size() != resultats.repere)
      cv::resize(image, image, resultats.repere);

    auto const cercle = [&](cv::Point2f p, cv::Scalar c) { cv::circle(image, p, 4, c, -1); };
    auto const texte = [&](cv::Point2f p, std::string const & t, cv::Scalar c)
    { cv::putText(image, t, p + cv::Point2f(0, 14), cv::FONT_HERSHEY_SIMPLEX, 0.5, c, 1); };
    dessinerCouleurs(resultats,
      [&](cv::Point2f p, cv::Point2f q, cv::Scalar c) { cv::rectangle(image, p, q, c, 2); },
      cercle, [&](cv::Point2f p, cv::Point2f q, cv::Scalar c) { cv::line(image, p, q, c, 1); }, texte);

    for (std::size_t i = 0; i < resultats.marqueurs.ids.size(); ++i)
    {
      auto const & coins = resultats.marqueurs.coins[i];
      for (std::size_t j = 0; j < coins.size(); ++j)
        cv::line(image, coins[j], coins[(j + 1) % coins.size()], {0, 255, 0}, 2);
    }
    dessinerAruco(resultats, [&](cv::Point2f p, cv::Point2f q, cv::Scalar c) { cv::line(image, p, q, c, 2); },
                  texte, cercle);
    dessinerRobot(resultats.repere, texte);

    auto const info = cadence(debut, resultats.marqueurs.pleinCadre) + " | " +
      std::to_string(image.cols) + "x" + std::to_string(image.rows);
    cv::putText(image, info, {5, image.rows - 6}, cv::FONT_HERSHEY_SIMPLEX, 0.5, {255, 255, 255}, 1);
    outframe.sendScaledCvBGR(image);
  }

#ifdef JEVOIS_PRO
  void process(jevois::InputFrame && inframe, jevois::GUIhelper & helper) override
  {
    auto const debut = Horloge::now();
    unsigned short winw, winh;
    helper.startFrame(winw, winh);
    try
    {
      int x = 0, y = 0;
      unsigned short w = 0, h = 0;
      helper.drawInputFrame("camera", inframe, x, y, w, h);
      auto const resultats = traiter(inframe, true);
      envoyer(resultats, debut);

      auto const rgba = [](cv::Scalar bgr)
      { return IM_COL32(int(bgr[2]), int(bgr[1]), int(bgr[0]), 255); };
      auto const ligne = [&](cv::Point2f p, cv::Point2f q, cv::Scalar c) { helper.drawLine(p.x, p.y, q.x, q.y, rgba(c)); };
      auto const cercle = [&](cv::Point2f p, cv::Scalar c) { helper.drawCircle(p.x, p.y, 4, rgba(c), true); };
      auto const texte = [&](cv::Point2f p, std::string const & t, cv::Scalar c)
      {
        helper.drawText(p.x + 1, p.y + 1, t, IM_COL32(0, 0, 0, 255));
        helper.drawText(p.x, p.y, t, rgba(c));
      };
      dessinerCouleurs(resultats,
        [&](cv::Point2f p, cv::Point2f q, cv::Scalar c) { helper.drawRect(p.x, p.y, q.x, q.y, rgba(c), false); },
        cercle, ligne, texte);

      auto const & marqueurs = resultats.marqueurs;
      // Contours et ID seulement : les axes sont dessinés par dessinerAruco, avec la même calibration
      // que celle utilisée pour l'UART.
      if (!marqueurs.ids.empty())
        itsArUco->drawDetections(helper, marqueurs.ids, marqueurs.coins, {}, {});
      dessinerAruco(resultats, ligne, texte, cercle);
      dessinerRobot(resultats.repere, texte);
      helper.drawText(5, 44, MODE_UART == ModeUart::Texte ? "JauneRougeArUcoCpp - UART texte" :
                     "JauneRougeArUcoCpp - UART binaire robot", IM_COL32(255, 255, 255, 255));
      helper.iinfo(inframe, cadence(debut, marqueurs.pleinCadre), winw, winh);
    }
    catch (...)
    {
      helper.endFrame();
      throw;
    }
    helper.endFrame();
  }
#endif

  // Position du robot calculée par le dsPIC (chaînage de quaternions), envoyée sur le port série :
  //   robotpos <etat> <id> <x_mm> <y_mm> <theta_dixiemes_deg> <odo_x_mm> <odo_y_mm> <odo_theta_dixiemes_deg>
  //            [<rel_etat> <rel_x_mm> <rel_y_mm> <rel_theta_dixiemes_deg>]   (estimation dans le repère ArUco)
  //            [<camera_z_mm> <rel_camera_z_mm>]   (hauteur de la caméra : au-dessus du sol / du centre de l'ArUco)
  void parseSerial(std::string const & str, std::shared_ptr<jevois::UserInterface> s) override
  {
    std::istringstream flux(str);
    std::string commande;
    flux >> commande;
    if (commande != "robotpos") return jevois::Module::parseSerial(str, s);
    PositionRobot p;
    long x, y, theta, odoX, odoY, odoTheta;
    if (!(flux >> p.etat >> p.id >> x >> y >> theta >> odoX >> odoY >> odoTheta))
      throw std::runtime_error("robotpos : 8 ou 12 nombres entiers attendus");
    p.x = x * 0.001; p.y = y * 0.001; p.theta = theta * 0.1;
    p.odoX = odoX * 0.001; p.odoY = odoY * 0.001; p.odoTheta = odoTheta * 0.1;
    long relX, relY, relTheta;
    if (flux >> p.relEtat >> relX >> relY >> relTheta)
    {
      p.relX = relX * 0.001; p.relY = relY * 0.001; p.relTheta = relTheta * 0.1;
      long cameraZ, relCameraZ;
      if (flux >> cameraZ >> relCameraZ) { p.cameraZ = cameraZ * 0.001; p.relCameraZ = relCameraZ * 0.001; p.avecZ = true; }
    }
    else p.relEtat = -1;
    p.recu = Horloge::now();
    std::lock_guard<std::mutex> verrou(itsMutexRobot);
    itsRobot = p;
  }

  void supportedCommands(std::ostream & os) override
  {
    os << "robotpos <etat> <id> <x_mm> <y_mm> <theta_0.1deg> <odo_x_mm> <odo_y_mm> <odo_theta_0.1deg> "
          "[<rel_etat> <rel_x_mm> <rel_y_mm> <rel_theta_0.1deg> [<camera_z_mm> <rel_camera_z_mm>]] - "
          "position du robot calculee par le dsPIC (affichage)" << std::endl;
  }

private:
  struct PositionRobot
  {
    int etat = -1, id = 0, relEtat = -1;
    double x = 0, y = 0, theta = 0, odoX = 0, odoY = 0, odoTheta = 0, relX = 0, relY = 0, relTheta = 0;
    double cameraZ = 0, relCameraZ = 0;
    bool avecZ = false;
    Horloge::time_point recu;
  };

  // Trois lignes en bas de l'image : les deux estimations de position calculées par le dsPIC
  // (table Eurobot, repère de l'ArUco vu) et l'odométrie.
  template <class Texte>
  void dessinerRobot(cv::Size repere, Texte texte) const
  {
    PositionRobot p;
    {
      std::lock_guard<std::mutex> verrou(itsMutexRobot);
      p = itsRobot;
    }
    float const y1 = float(repere.height) - 86.0F, y2 = y1 + 20.0F, y3 = y2 + 20.0F;
    if (p.etat < 0 || Horloge::now() - p.recu > std::chrono::seconds(1))
    {
      texte({5, y1}, "Robot (dsPIC) : aucune position recue (liaison robot -> camera ?)", {160, 160, 160});
      return;
    }
    static std::array<char const *, 5> const etats {{
      "OK", "ArUco absent de la table du robot", "orientation ambigue", "pas de marqueur", "INCOHERENT (reglages ?)" }};
    auto nomEtat = [](int e) { return e >= 0 && e < int(etats.size()) ? etats[std::size_t(e)] : "etat inconnu"; };
    cv::Scalar const vert(0, 255, 0), orange(0, 128, 255);

    auto ligne1 = texteNumerique(3);
    ligne1 << "Estimation position robot (table Eurobot) : ";
    cv::Scalar couleur1 = vert;
    if (p.etat == 0 || p.etat == 4)
    {
      ligne1 << "x = " << p.x << " m   y = " << p.y << " m   theta = " << std::setprecision(1) << p.theta
             << " deg   [ArUco " << p.id << "]";
      if (p.avecZ) ligne1 << std::setprecision(3) << "   camera : z = " << p.cameraZ << " m (sol)";
      if (p.etat == 4) { ligne1 << "  " << nomEtat(4); couleur1 = orange; }
    }
    else { ligne1 << nomEtat(p.etat); couleur1 = orange; }

    auto ligne2 = texteNumerique(3);
    ligne2 << "Estimation position robot (repere ArUco " << p.id << ") : ";
    cv::Scalar couleur2 = vert;
    if (p.relEtat == 0 || p.relEtat == 2)
    {
      ligne2 << "x = " << p.relX << " m   y = " << p.relY << " m   theta = " << std::setprecision(1) << p.relTheta
             << " deg";
      if (p.avecZ) ligne2 << std::setprecision(3) << "   camera : z = " << p.relCameraZ << " m (centre ArUco)";
      if (p.relEtat == 2) { ligne2 << "  (orientation ambigue)"; couleur2 = orange; }
    }
    else { ligne2 << (p.relEtat < 0 ? "non recue (robot a mettre a jour)" : nomEtat(p.relEtat)); couleur2 = orange; }

    auto ligne3 = texteNumerique(3);
    ligne3 << "Odometrie robot : x = " << p.odoX << " m   y = " << p.odoY << " m   theta = " << std::setprecision(1)
           << p.odoTheta << " deg";
    texte({5, y1}, ligne1.str(), couleur1);
    texte({5, y2}, ligne2.str(), couleur2);
    texte({5, y3}, ligne3.str(), {255, 255, 255});
  }

  Resultats traiter(jevois::InputFrame & inframe, bool annotations)
  {
    auto const & principal = inframe.get();
    auto const & analyse = inframe.getp();
    cv::Size const repere(int(analyse.width), int(analyse.height));
    bool const grisNatif = analyse.fmt == V4L2_PIX_FMT_GREY;
    auto const & sourceCouleurs = grisNatif ? principal : analyse;

    // Les deux tâches lisent les buffers. On les rejoint avant de rendre la trame au pilote.
    auto futur = jevois::async([this, &sourceCouleurs, repere, annotations]()
      { return detecterCouleurs(sourceCouleurs, repere, annotations); });
    Marqueurs marqueurs;
    try
    {
      cv::Mat const gris = grisNatif ? jevois::rawimage::cvImage(analyse) :
                                      jevois::rawimage::convertToCvGray(analyse);
      marqueurs = detecterMarqueurs(gris);
      for (std::size_t i = 0; i < marqueurs.ids.size(); ++i)
        marqueurs.poses.push_back(estimerPose(marqueurs.ids[i], marqueurs.coins[i], repere));
    }
    catch (...)
    {
      futur.wait();
      throw;
    }
    return {std::move(marqueurs), futur.get(), repere};
  }

  Marqueurs detecterMarqueurs(cv::Mat const & gris)
  {
    Marqueurs marqueurs;
    // En recherche multi-ID, redécouvre périodiquement les marqueurs hors de la zone.
    bool const verifierPleinCadre = ID_ARUCO_CIBLE < 0 &&
      itsImagesDepuisPleinCadre >= INTERVALLE_PLEIN_CADRE - 1;
    if (itsZone.area() > 0 && itsTailleZone == gris.size() && !verifierPleinCadre)
    {
      itsArUco->detectMarkers(gris(itsZone), marqueurs.ids, marqueurs.coins);
      if (std::find(marqueurs.ids.begin(), marqueurs.ids.end(), itsIdZone) != marqueurs.ids.end())
      {
        marqueurs.pleinCadre = false;
        cv::Point2f const decalage(float(itsZone.x), float(itsZone.y));
        for (auto & coins : marqueurs.coins)
          for (auto & p : coins) p += decalage;
        if (ID_ARUCO_CIBLE < 0) ++itsImagesDepuisPleinCadre;
      }
    }

    if (marqueurs.pleinCadre)
    {
      marqueurs.ids.clear();
      marqueurs.coins.clear();
      itsArUco->detectMarkers(gris, marqueurs.ids, marqueurs.coins);
      itsImagesDepuisPleinCadre = 0;
    }

    itsTailleZone = gris.size();
    itsZone = {};
    itsIdZone = -1;
    if (ID_ARUCO_CIBLE >= 0 || marqueurs.ids.size() == 1)
    {
      for (std::size_t i = 0; i < marqueurs.ids.size(); ++i)
      {
        if (ID_ARUCO_CIBLE >= 0 && marqueurs.ids[i] != ID_ARUCO_CIBLE) continue;
        auto const r = cv::boundingRect(marqueurs.coins[i]);
        int const marge = std::max(32, std::max(r.width, r.height));
        itsZone = cv::Rect(r.x - marge, r.y - marge, r.width + 2 * marge, r.height + 2 * marge) &
          cv::Rect(0, 0, gris.cols, gris.rows);
        itsIdZone = marqueurs.ids[i];
        break;
      }
    }

    // Corrige les coins pour la pose, surtout à distance. La lecture d'ID reste native.
    auto const maintenant = Horloge::now();
    if (!marqueurs.ids.empty() && maintenant >= itsProchainEnvoi)
      raffinerCoins(gris, marqueurs);
    return marqueurs;
  }

  static void raffinerCoins(cv::Mat const & gris, Marqueurs & marqueurs)
  {
    for (auto & coins : marqueurs.coins)
    {
      int const fenetre = std::clamp(int(cv::arcLength(coins, true) / 80.0), 1, 5);
      bool const dedans = std::all_of(coins.begin(), coins.end(), [&](cv::Point2f p)
      {
        return p.x > fenetre && p.y > fenetre &&
          p.x < gris.cols - fenetre - 1 && p.y < gris.rows - fenetre - 1;
      });
      if (dedans)
        cv::cornerSubPix(gris, coins, {fenetre, fenetre}, {-1, -1},
                        {cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 20, 0.03});
    }
  }

  void preparerImageCouleurs(jevois::RawImage const & source)
  {
    // Convertir le signal de la caméra avant de réduire l'image préserve mieux
    // les teintes à la limite des seuils que le mélange des paires YUYV.
    cv::Mat const bgr = jevois::rawimage::convertToCvBGR(source);
    cv::Size const reduite = tailleCouleurs(bgr.size());
    if (reduite != bgr.size())
    {
      cv::resize(bgr, itsBgr, reduite, 0, 0, cv::INTER_AREA);
      cv::cvtColor(itsBgr, itsHsv, cv::COLOR_BGR2HSV);
    }
    else cv::cvtColor(bgr, itsHsv, cv::COLOR_BGR2HSV);
  }

  Couleurs detecterCouleurs(jevois::RawImage const & source, cv::Size repere, bool annotations)
  {
    Couleurs resultat;
    if (source.fmt == V4L2_PIX_FMT_GREY) return resultat;

    preparerImageCouleurs(source);
    cv::inRange(itsHsv, cv::Scalar(0, 180, 120), cv::Scalar(6, 255, 255), itsMasques[0]);
    cv::inRange(itsHsv, cv::Scalar(174, 180, 120), cv::Scalar(179, 255, 255), itsRougeHaut);
    cv::bitwise_or(itsMasques[0], itsRougeHaut, itsMasques[0]);
    cv::inRange(itsHsv, cv::Scalar(20, 100, 80), cv::Scalar(35, 255, 255), itsMasques[1]);

    int const w = itsHsv.cols, h = itsHsv.rows;
    if (annotations) resultat.hsvCentre = itsHsv.at<cv::Vec3b>(h / 2, w / 2);
    for (std::size_t i = 0; i < itsMasques.size(); ++i)
    {
      auto & masque = itsMasques[i];
      cv::morphologyEx(masque, masque, cv::MORPH_OPEN, itsNoyau);
      cv::morphologyEx(masque, masque, cv::MORPH_CLOSE, itsNoyau);
      std::vector<std::vector<cv::Point>> contours;
      cv::findContours(masque, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
      for (auto const & contour : contours)
      {
        if (cv::contourArea(contour) < 300.0) continue;
        ++resultat.nombres[i];

        // La position au sol est calculée dans tous les modes : le robot en a besoin
        // même sans affichage.
        auto const r = cv::boundingRect(contour);
        int const droite = r.x + r.width - 1, bas = r.y + r.height - 1;
        double const u = (r.x + 0.5 * (r.width - 1)) / (w - 1), v = double(bas) / (h - 1);
        float const sx = float(repere.width - 1) / (w - 1), sy = float(repere.height - 1) / (h - 1);
        std::string mesure = "distance indeterminee";
        if (r.x == 0 || droite == w - 1 || bas == h - 1) mesure = "objet coupe";
        else if (auto const sol = positionSol(u, v))
        {
          auto & proche = resultat.plusProche[i];
          if (!proche || sol->distance() < proche->distance()) proche = sol;
          auto texte = texteNumerique(2);
          texte << "~ " << sol->distance() << " m";
          mesure = texte.str();
        }
        if (!annotations) continue;

        auto uv = texteNumerique(4);
        uv << "u=" << u << " v=" << v;
        resultat.objets.push_back({
          i, {r.x * sx, r.y * sy}, {droite * sx, bas * sy}, {float(u * (repere.width - 1)), bas * sy},
          std::string(NOMS[i]) + " " + mesure, uv.str()
        });
      }
    }
    return resultat;
  }

  std::optional<PointSol> positionSol(double u, double v) const
  {
    auto const p = itsHomographie * cv::Vec3d(u, v, 1.0);
    if (p[2] * itsDenomReference <= 0 || std::abs(p[2]) < itsMargeHorizon) return {};
    double const x = p[0] / p[2], z = p[1] / p[2];
    if (!std::isfinite(x) || !std::isfinite(z) || z < 0.0) return {};
    return PointSol{x, z};
  }

  template <class Rectangle, class Cercle, class Ligne, class Texte>
  static void dessinerCouleurs(Resultats const & resultats, Rectangle rectangle, Cercle cercle, Ligne ligne, Texte texte)
  {
    auto const & taille = resultats.repere;
    auto const point = [&](cv::Point2f p) { return cv::Point2f(p.x * (taille.width - 1), p.y * (taille.height - 1)); };
    for (std::size_t i = 0; i < POINTS_IMAGE.size(); ++i)
      ligne(point(POINTS_IMAGE[i]), point(POINTS_IMAGE[(i + 1) % POINTS_IMAGE.size()]), {255, 200, 0});

    for (auto const & objet : resultats.couleurs.objets)
    {
      auto const couleur = TEINTES[objet.couleur];
      rectangle(objet.debut, objet.fin, couleur);
      cercle(objet.pied, couleur);
      float const ty = std::max(36.0F, objet.debut.y - 36.0F);
      texte({objet.debut.x, ty}, objet.label, couleur);
      texte({objet.debut.x, ty + 18.0F}, objet.coordonnees, couleur);
    }
    texte({5, 4}, "Distance au sol estimee", {255, 255, 255});
    auto const & couleurs = resultats.couleurs;
    if (couleurs.hsvCentre)
    {
      auto const & hsv = *couleurs.hsvCentre;
      std::string const statut = "ROUGE : " + std::to_string(couleurs.nombres[0]) +
        "  JAUNE : " + std::to_string(couleurs.nombres[1]) +
        "  |  HSV centre : " + std::to_string(hsv[0]) + "/" + std::to_string(hsv[1]) +
        "/" + std::to_string(hsv[2]);
      texte({5, 24}, statut, {255, 255, 255});
    }
    else texte({5, 24}, "Couleurs : flux monochrome. Choisir YUYV + GREY.", {255, 255, 255});
  }

  // Axes x (rouge), y (vert), z (bleu) de chaque marqueur, sa distance, et la caméra vue depuis le marqueur suivi.
  template <class Ligne, class Texte, class Cercle>
  void dessinerAruco(Resultats const & resultats, Ligne ligne, Texte texte, Cercle cercle) const
  {
    cv::Scalar const blanc(255, 255, 255), magenta(255, 0, 255);
    std::array<cv::Scalar, 3> const couleursAxes {{ {0, 0, 255}, {0, 255, 0}, {255, 0, 0} }};
    std::array<char const *, 3> const nomsAxes {{ "x", "y", "z" }};
    auto const & marqueurs = resultats.marqueurs;

    std::optional<std::size_t> reference;
    for (std::size_t i = 0; i < marqueurs.ids.size(); ++i)
    {
      auto const & coins = marqueurs.coins[i];
      auto const & pose = marqueurs.poses[i];
      float bas = coins[0].y, gauche = coins[0].x;
      for (auto const & p : coins) { bas = std::max(bas, p.y); gauche = std::min(gauche, p.x); }

      auto etiquette = texteNumerique(1);
      etiquette << "id " << marqueurs.ids[i] << " : ";
      if (pose) etiquette << pose->distanceCm() << " cm" << (pose->ambigue ? " (orientation ambigue)" : "");
      else etiquette << "distance ? (" << nomEtat(etatPose(pose)) << ")";
      texte({gauche, bas + 4.0F}, etiquette.str(), {0, 255, 0});
      if (!pose) continue;

      if (!reference || marqueurs.ids[i] == itsDernierId) reference = i;
      auto const couleursPose = pose->ambigue ? std::array<cv::Scalar, 3>{{ {0, 128, 255}, {0, 128, 255}, {0, 128, 255} }} :
                                                  couleursAxes;
      double const longueur = LONGUEUR_AXES * coteMarqueurMm(marqueurs.ids[i]);
      std::vector<cv::Point3d> axes3d {{0, 0, 0}, {longueur, 0, 0}, {0, longueur, 0}, {0, 0, longueur}};
      std::vector<cv::Point2d> axes2d;
      projeter(axes3d, *pose, axes2d);
      cv::Point2f const origine(axes2d[0]);
      for (int a = 0; a < 3; ++a)
      {
        // Un axe qui passe derrière la caméra ne peut pas être dessiné.
        cv::Vec3d const bout = pose->R * cv::Vec3d(axes3d[a + 1]) + pose->translation;
        if (bout[2] <= 1.0) continue;
        cv::Point2f const p(axes2d[a + 1]);
        ligne(origine, p, couleursPose[a]);
        texte(p, nomsAxes[a], couleursPose[a]);
      }
      cercle(origine, blanc);
    }

    if (!reference)
    {
      texte({5, 64}, marqueurs.ids.empty() ? "Camera : aucun ArUco visible" :
                     "Camera : pose ArUco impossible (calibration ?)", blanc);
      return;
    }
    auto const & pose = *marqueurs.poses[*reference];
    VueCamera const vue(pose);
    auto ligne1 = texteNumerique(1), ligne2 = texteNumerique(1), ligne3 = texteNumerique(1);
    auto const & c = vue.position;
    ligne1 << "Camera vue depuis ArUco " << marqueurs.ids[*reference] << " : X=" << c[0] << " Y=" << c[1]
           << " Z=" << c[2] << " cm, distance " << vue.distance << " cm";
    ligne2 << "Vecteur directeur " << texteVecteur(vue.direction, 3) << "  azimut " << vue.azimut
           << "  elevation " << vue.elevation << "  incidence " << vue.incidence << " deg";
    if (vue.pointVise) ligne3 << "Axe camera -> plan du marqueur en X=" << (*vue.pointVise)[0]
                              << " Y=" << (*vue.pointVise)[1] << " cm";
    else ligne3 << "Axe camera parallele au plan du marqueur";
    auto orientation = texteNumerique(1);
    orientation << "Orientation camera (Euler) : Roll = " << sansMoinsZero(vue.roll) << " deg   Pitch = "
                << sansMoinsZero(vue.pitch) << " deg   Yaw = " << sansMoinsZero(vue.yaw) << " deg" << (pose.ambigue ? "   (orientation ambigue)" : "");
    texte({5, 64}, ligne1.str(), magenta);
    texte({5, 84}, ligne2.str(), magenta);
    texte({5, 104}, orientation.str(), magenta);
    texte({5, 124}, ligne3.str(), magenta);

    // Roll / pitch / yaw, instantanés et moyennés sur 1 s pour régler la caméra.
    // Vert quand les trois moyennes sont sous SEUIL_ALIGNEMENT_DEG (caméra parallèle au marqueur).
    auto const maintenant = Horloge::now();
    int const idReference = marqueurs.ids[*reference];
    if (idReference != itsIdAngles) itsAngles.clear();
    itsIdAngles = idReference;
    auto const & q = vue.orientation;
    if (!pose.ambigue) itsAngles.push_back({maintenant, cv::Vec4d(q.w, q.x, q.y, q.z)});
    while (!itsAngles.empty() && maintenant - itsAngles.front().first > std::chrono::seconds(1)) itsAngles.pop_front();
    auto ligne4 = texteNumerique(1);
    cv::Scalar couleurAngles = magenta;
    if (!itsAngles.empty())
    {
      // Moyenne faite sur les quaternions, puis convertie en angles d'Euler.
      std::vector<Quaternion> quaternions;
      for (auto const & a : itsAngles) quaternions.push_back({a.second[0], a.second[1], a.second[2], a.second[3]});
      cv::Vec3d const moyenne = moyenneQuaternions(quaternions).euler();
      ligne4 << "Moyenne 1 s : Roll = " << sansMoinsZero(moyenne[0]) << " deg   Pitch = "
             << sansMoinsZero(moyenne[1]) << " deg   Yaw = " << sansMoinsZero(moyenne[2]) << " deg";
      bool const aligne = std::abs(moyenne[0]) < SEUIL_ALIGNEMENT_DEG && std::abs(moyenne[1]) < SEUIL_ALIGNEMENT_DEG &&
                          std::abs(moyenne[2]) < SEUIL_ALIGNEMENT_DEG;
      if (aligne) { ligne4 << "   ALIGNE"; couleurAngles = cv::Scalar(0, 255, 0); }
    }
    else ligne4 << "Moyenne 1 s : indisponible (orientation ambigue)";
    texte({5, 144}, ligne4.str(), couleurAngles);

    // Lien caméra <-> ArUco pour le chaînage (repère caméra robotique : x devant, y gauche, z haut).
    auto const liens = lienCameraAruco(pose);
    cv::Scalar const cyan(255, 255, 0);
    texte({5, 164}, "Chainage Ar/C : t = " + texteVecteur(liens.first.t, 3) + " m   q = " +
                    texteQuaternion(liens.first.q), cyan);
    texte({5, 184}, "Chainage C/Ar : t = " + texteVecteur(liens.second.t, 3) + " m   q = " +
                    texteQuaternion(liens.second.q), cyan);

    // Point où l'axe optique traverse le plan du marqueur, relié à l'origine du marqueur.
    if (vue.pointVise)
    {
      std::vector<cv::Point3d> const points3d {{0, 0, 0}, {(*vue.pointVise)[0] * 10.0, (*vue.pointVise)[1] * 10.0, 0}};
      std::vector<cv::Point2d> points2d;
      projeter(points3d, pose, points2d);
      cv::Point2f const vise(points2d[1]);
      ligne(cv::Point2f(points2d[0]), vise, magenta);
      ligne(vise + cv::Point2f(-12, 0), vise + cv::Point2f(12, 0), magenta);
      ligne(vise + cv::Point2f(0, -12), vise + cv::Point2f(0, 12), magenta);
      texte(vise + cv::Point2f(6, 6), "axe camera", magenta);
    }
  }

  std::optional<Pose> estimerPose(int id, Coins const & coins, cv::Size repere)
  {
    if (!itsCalibrationRecherchee)
    {
      itsCalibrationRecherchee = true;
      try
      {
        auto calib = engine()->loadCameraCalibration("calibration", true);
        bool const resolutionValide = (calib.w == 0 || calib.w == repere.width) &&
                                      (calib.h == 0 || calib.h == repere.height);
        if (resolutionValide && calib.camMatrix.rows == 3 && calib.camMatrix.cols == 3 &&
            cv::checkRange(calib.camMatrix))
        {
          cv::Mat matrice;
          calib.camMatrix.convertTo(matrice, CV_64F);
          // Modèle standard, ou fisheye (objectif grand angle, CalibrateCamera avec fishEye = true :
          // 4 coefficients de distorsion).
          bool const distorsionValide = cv::checkRange(calib.distCoeffs) &&
                                        (!calib.fisheye || calib.distCoeffs.total() == 4);
          if (matrice.at<double>(0, 0) > 1 && matrice.at<double>(1, 1) > 1 && distorsionValide)
          {
            itsMatrice = std::move(matrice);
            calib.distCoeffs.convertTo(itsDistorsion, CV_64F);
            itsFisheye = calib.fisheye;
            LINFO("Calibration " << (itsFisheye ? "fisheye" : "standard") << " chargee : fx = " << itsMatrice.at<double>(0, 0)
                  << " fy = " << itsMatrice.at<double>(1, 1));
          }
        }
      }
      catch (std::exception const &)
      {
        // L'UART signale SANS_CALIBRATION sans supprimer les coordonnées 2D.
      }
    }

    if (itsMatrice.empty()) return {};
    float const d = float(0.5 * coteMarqueurMm(id));
    if (!std::isfinite(d) || d <= 0) return {};
    std::vector<cv::Point3f> const objet {{-d, d, 0}, {d, d, 0}, {d, -d, 0}, {-d, -d, 0}};

    // Objectif fisheye : on redresse d'abord les coins (image "pinhole" idéale de même matrice), puis la pose
    // se calcule sans distorsion. Modèle standard : la distorsion est gérée directement par OpenCV.
    Coins coinsCalcul = coins;
    cv::Mat distorsionCalcul = itsDistorsion;
    if (itsFisheye)
    {
      try
      {
        cv::fisheye::undistortPoints(coins, coinsCalcul, itsMatrice, itsDistorsion, cv::noArray(), itsMatrice);
      }
      catch (cv::Exception const &)
      {
        return {};
      }
      distorsionCalcul = cv::Mat();
    }
    // Candidats : les deux solutions IPPE_SQUARE + la solution SQPnP, chacune affinée (Levenberg-Marquardt).
    // Selon la version d'OpenCV, IPPE_SQUARE peut renvoyer une seconde solution fausse et manquer la bonne
    // orientation ; l'affinage et SQPnP la retrouvent. Les candidats sont ensuite classés par erreur de
    // reprojection recalculée ici (celle renvoyée par OpenCV n'est pas fiable pour IPPE_SQUARE).
    std::vector<Pose> solutions;
    for (cv::SolvePnPMethod const methode : {cv::SOLVEPNP_IPPE_SQUARE, cv::SOLVEPNP_SQPNP})
    {
      try
      {
        std::vector<cv::Mat> rotations, translations;
        cv::solvePnPGeneric(objet, coinsCalcul, itsMatrice, distorsionCalcul, rotations, translations, false, methode);
        for (std::size_t k = 0; k < rotations.size(); ++k)
        {
          cv::Mat r, t;
          rotations[k].convertTo(r, CV_64F);
          translations[k].convertTo(t, CV_64F);
          cv::solvePnPRefineLM(objet, coinsCalcul, itsMatrice, distorsionCalcul, r, t);
          Pose pose;
          pose.rotation = cv::Vec3d(r.reshape(1, 3));
          pose.translation = cv::Vec3d(t.reshape(1, 3));
          if (!cv::checkRange(pose.rotation) || !cv::checkRange(pose.translation) || pose.translation[2] <= 0.0)
            continue;
          cv::Rodrigues(pose.rotation, pose.R);
          std::vector<cv::Point2f> projetes;
          cv::projectPoints(objet, pose.rotation, pose.translation, itsMatrice, distorsionCalcul, projetes);
          double somme = 0.0;
          for (std::size_t j = 0; j < projetes.size(); ++j)
            somme += std::pow(cv::norm(projetes[j] - coinsCalcul[j]), 2);
          pose.erreurPx = std::sqrt(somme / projetes.size());

          // Deux candidats de même orientation (à 2 degrés près) sont le même : on garde le meilleur.
          auto const doublon = std::find_if(solutions.begin(), solutions.end(),
                                            [&](Pose const & p) { return ecartAngulaire(p.R, pose.R) < 2.0; });
          if (doublon == solutions.end()) solutions.push_back(pose);
          else if (pose.erreurPx < doublon->erreurPx) *doublon = pose;
        }
      }
      catch (cv::Exception const &)
      {
        // Méthode indisponible ou échec : on garde les autres candidats.
      }
    }
    if (solutions.empty()) return {};
    std::sort(solutions.begin(), solutions.end(),
              [](Pose const & a, Pose const & b) { return a.erreurPx < b.erreurPx; });

    Pose pose = solutions[0];
    auto const maintenant = Horloge::now();
    if (solutions.size() > 1 &&
        solutions[1].erreurPx < SEUIL_AMBIGUITE * std::max(solutions[0].erreurPx, BRUIT_COINS_PX))
    {
      // Ambiguë : on reste cohérent avec l'orientation vue juste avant pour ce même marqueur.
      auto const precedente = itsOrientations.find(id);
      if (precedente != itsOrientations.end() && maintenant - precedente->second.second < MEMOIRE_ORIENTATION)
      {
        auto const & avant = precedente->second.first;
        if (ecartAngulaire(avant, solutions[1].R) < ecartAngulaire(avant, solutions[0].R)) pose = solutions[1];
      }
      pose.ambigue = true;
    }
    itsOrientations[id] = {pose.R, maintenant};
    return pose;
  }

  // Angle (deg) de la rotation qui passe de l'orientation A à l'orientation B.
  static double ecartAngulaire(cv::Matx33d const & A, cv::Matx33d const & B)
  {
    return enDegres(std::acos(std::clamp((cv::trace(A.t() * B) - 1.0) / 2.0, -1.0, 1.0)));
  }

  // Repère caméra "robotique" Cr : x devant (axe optique), y à gauche, z en haut.
  // Passage depuis le repère caméra OpenCV (x droite, y bas, z devant) : x_r = z, y_r = -x, z_r = -y.
  static Transformation cameraRobotiqueDepuisOpenCV()
  {
    // Rotation [[0,0,1],[-1,0,0],[0,-1,0]] : 120 deg autour de (-1,1,-1)/sqrt(3) -> q = (1/2, -1/2, 1/2, -1/2).
    return {Quaternion{0.5, -0.5, 0.5, -0.5}, cv::Vec3d(0, 0, 0)};
  }

  // Lien caméra <-> ArUco, en mètres, prêt à être chaîné (repère caméra robotique Cr) :
  //   first  = T(Cr <- Ar) : l'ArUco vu depuis la caméra ("Ar/C")
  //   second = T(Ar <- Cr) : la caméra vue depuis l'ArUco ("C/Ar")
  static std::pair<Transformation, Transformation> lienCameraAruco(Pose const & pose)
  {
    Transformation const cameraOpenCVDepuisAruco{Quaternion::depuisRodrigues(pose.rotation), pose.translation * 0.001};
    Transformation const arucoDansCamera = cameraRobotiqueDepuisOpenCV() * cameraOpenCVDepuisAruco;
    return {arucoDansCamera, arucoDansCamera.inverse()};
  }

  // Projection de points 3D du repère marqueur dans l'image réelle (avec la distorsion de l'objectif).
  void projeter(std::vector<cv::Point3d> const & points, Pose const & pose, std::vector<cv::Point2d> & image) const
  {
    if (itsFisheye) cv::fisheye::projectPoints(points, image, pose.rotation, pose.translation, itsMatrice, itsDistorsion);
    else cv::projectPoints(points, pose.rotation, pose.translation, itsMatrice, itsDistorsion, image);
  }

  trame_robot::EtatAruco etatPose(std::optional<Pose> const & pose) const
  {
    if (pose) return trame_robot::EtatAruco::Ok;
    return itsMatrice.empty() ? trame_robot::EtatAruco::SansCalibration : trame_robot::EtatAruco::PoseInvalide;
  }

  void envoyer(Resultats const & resultats, Horloge::time_point maintenant)
  {
    if (MODE_UART != ModeUart::Binaire) envoyerCouleursTexte(resultats.couleurs);
    if (MESSAGES_TERMINAL && maintenant >= itsProchainTerminal)
    {
      ecrireTerminal(resultats);
      itsProchainTerminal = maintenant + PERIODE_TERMINAL;
    }
    if (maintenant < itsProchainEnvoi) return;

    auto const & marqueurs = resultats.marqueurs;
    std::optional<std::size_t> choisi;
    int nombreVisibles = 0;
    auto cle = [&](int id) { return std::make_pair(id <= itsDernierId, id); };
    for (std::size_t i = 0; i < marqueurs.ids.size(); ++i)
    {
      int const id = marqueurs.ids[i];
      if (ID_ARUCO_CIBLE >= 0 && id != ID_ARUCO_CIBLE) continue;
      ++nombreVisibles;
      if (!choisi || cle(id) < cle(marqueurs.ids[*choisi])) choisi = i;
    }
    // En mode texte seul, on garde l'ancien comportement : rien tant qu'aucun marqueur n'est vu.
    if (!choisi && MODE_UART == ModeUart::Texte) return;

    // Le robot reçoit une trame toutes les 100 ms, même sans marqueur : il sait ainsi
    // que la caméra est vivante et que la cible a disparu.
    auto etat = trame_robot::EtatAruco::AucunMarqueur;
    int id = -1;
    double u = 0.0, v = 0.0;
    std::optional<Pose> pose;
    if (choisi)
    {
      id = marqueurs.ids[*choisi];
      auto const uv = centreNormalise(marqueurs.coins[*choisi], resultats.repere);
      u = uv.x;
      v = uv.y;
      pose = marqueurs.poses[*choisi];
      etat = etatPose(pose);
      itsDernierId = id;
    }

    if (MODE_UART != ModeUart::Texte)
    {
      jevois::Module::sendSerial(trameAruco(etat, nombreVisibles, id, pose, u, v));
      jevois::Module::sendSerial(trameCouleurs(resultats.couleurs));
      jevois::Module::sendSerial(trameAxes(etat, id, pose));
      jevois::Module::sendSerial(trameVecteur(etat, id, pose));
      jevois::Module::sendSerial(trameChaine(etat, id, pose));
    }
    if (MODE_UART != ModeUart::Binaire && choisi)
    {
      jevois::Module::sendSerial(ligneAruco(etat, id, pose, u, v));
      if (pose)
      {
        VueCamera const vue(*pose);
        jevois::Module::sendSerial(ligneCamera(id, vue, pose->ambigue));
        jevois::Module::sendSerial(ligneOrientation(id, vue, pose->ambigue));
        jevois::Module::sendSerial(ligneChaine(id, *pose));
      }
    }

    itsProchainEnvoi = maintenant + PERIODE_ENVOI;
  }

  // Centre du marqueur dans l'image, coordonnées 0..1.
  static cv::Point2d centreNormalise(Coins const & coins, cv::Size repere)
  {
    cv::Point2d centre;
    for (auto const & p : coins) centre += cv::Point2d(p);
    centre *= 1.0 / coins.size();
    return {centre.x / (repere.width - 1), centre.y / (repere.height - 1)};
  }

  static double angleDeg(cv::Vec3d const & p) { return enDegres(std::atan2(p[0], p[2])); }

  static void f32x3(trame_robot::Payload & payload, cv::Vec3d const & v)
  {
    for (int i = 0; i < 3; ++i) payload.f32(float(v[i]));
  }

  static void entete(trame_robot::Payload & payload, trame_robot::EtatAruco etat, int octet1, int id)
  {
    payload.u8(std::uint8_t(etat));
    payload.u8(std::uint8_t(std::clamp(octet1, 0, 255)));
    payload.u16(id < 0 ? 0xFFFF : std::uint16_t(id));
  }

  static std::string trameAruco(trame_robot::EtatAruco etat, int nombreVisibles, int id,
                                std::optional<Pose> const & pose, double u, double v)
  {
    trame_robot::Payload payload;
    entete(payload, etat, nombreVisibles, id);
    cv::Vec3d const p = pose ? pose->origineCm() : cv::Vec3d(0, 0, 0);
    payload.f32(pose ? float(pose->distanceCm()) : 0.0F); // distance (cm)
    f32x3(payload, p);                                    // X droite, Y bas, Z devant (cm)
    payload.f32(pose ? float(angleDeg(p)) : 0.0F);        // angle (deg), positif à droite
    payload.f32(float(u));
    payload.f32(float(v));
    return trame_robot::encoder(trame_robot::FCT_CAMERA_ARUCO, payload.octets());
  }

  static std::string trameCouleurs(Couleurs const & couleurs)
  {
    trame_robot::Payload payload;
    std::uint8_t drapeaux = 0;
    for (std::size_t i = 0; i < 2; ++i)
      if (couleurs.plusProche[i]) drapeaux |= std::uint8_t(1U << i);
    payload.u8(std::uint8_t(std::min(couleurs.nombres[0], 255)));
    payload.u8(std::uint8_t(std::min(couleurs.nombres[1], 255)));
    payload.u8(drapeaux); // bit0 : position ROUGE valide, bit1 : position JAUNE valide
    payload.u8(0);        // réservé
    for (std::size_t i = 0; i < 2; ++i)
    {
      PointSol const p = couleurs.plusProche[i] ? *couleurs.plusProche[i] : PointSol{0, 0};
      payload.f32(float(p.x));                                              // m, à droite
      payload.f32(float(p.z));                                              // m, devant
      payload.f32(couleurs.plusProche[i] ? float(p.distance()) : 0.0F);     // m
    }
    return trame_robot::encoder(trame_robot::FCT_CAMERA_COULEURS, payload.octets());
  }

  // Octet 1 des trames 0x0092 et 0x0093.
  static int drapeaux(std::optional<Pose> const & pose, bool pointVise)
  {
    return (pointVise ? 1 : 0) | (pose && pose->ambigue ? 2 : 0);
  }

  // 0x0092 : origine et axes x, y, z du marqueur dans le repère caméra.
  static std::string trameAxes(trame_robot::EtatAruco etat, int id, std::optional<Pose> const & pose)
  {
    trame_robot::Payload payload;
    entete(payload, etat, drapeaux(pose, false), id); // octet 1 : bit1 = orientation ambiguë
    payload.f32(pose ? float(pose->distanceCm()) : 0.0F);     // distance caméra -> marqueur (cm)
    f32x3(payload, pose ? pose->origineCm() : cv::Vec3d());   // origine (cm)
    for (int i = 0; i < 3; ++i)
      f32x3(payload, pose ? pose->axe(i) : cv::Vec3d());      // axe x, puis y, puis z (unitaires)
    return trame_robot::encoder(trame_robot::FCT_CAMERA_ARUCO_AXES, payload.octets());
  }

  // 0x0093 : caméra dans le repère du marqueur.
  static std::string trameVecteur(trame_robot::EtatAruco etat, int id, std::optional<Pose> const & pose)
  {
    trame_robot::Payload payload;
    std::optional<VueCamera> vue;
    if (pose) vue.emplace(*pose);
    entete(payload, etat, drapeaux(pose, vue && vue->pointVise), id); // bit0 point visé valide, bit1 ambiguë
    f32x3(payload, vue ? vue->position : cv::Vec3d());         // position caméra (cm)
    f32x3(payload, vue ? vue->direction : cv::Vec3d());        // vecteur directeur (unitaire)
    payload.f32(vue ? float(vue->distance) : 0.0F);            // cm
    payload.f32(vue ? float(vue->azimut) : 0.0F);              // deg
    payload.f32(vue ? float(vue->elevation) : 0.0F);           // deg
    payload.f32(vue ? float(vue->incidence) : 0.0F);           // deg
    cv::Vec2d const vise = vue && vue->pointVise ? *vue->pointVise : cv::Vec2d();
    payload.f32(float(vise[0]));                               // point visé x (cm)
    payload.f32(float(vise[1]));                               // point visé y (cm)
    payload.f32(vue ? float(vue->roll) : 0.0F);                // roll (deg)
    payload.f32(vue ? float(vue->pitch) : 0.0F);               // pitch (deg)
    payload.f32(vue ? float(vue->yaw) : 0.0F);                 // yaw (deg)
    Quaternion const q = vue ? vue->orientation : Quaternion{0, 0, 0, 0};
    payload.f32(float(q.w));                                   // quaternion d'orientation w, x, y, z
    payload.f32(float(q.x));
    payload.f32(float(q.y));
    payload.f32(float(q.z));
    return trame_robot::encoder(trame_robot::FCT_CAMERA_VECTEUR, payload.octets());
  }

  // 0x0094 : lien caméra <-> ArUco pour le chaînage (translations en m, quaternions unitaires w >= 0).
  static std::string trameChaine(trame_robot::EtatAruco etat, int id, std::optional<Pose> const & pose)
  {
    trame_robot::Payload payload;
    entete(payload, etat, drapeaux(pose, false), id); // octet 1 : bit1 = orientation ambiguë
    Transformation nulle{Quaternion{0, 0, 0, 0}, cv::Vec3d()};
    auto liens = pose ? lienCameraAruco(*pose) : std::make_pair(nulle, nulle);
    for (auto const & lien : {liens.first, liens.second})
    {
      f32x3(payload, lien.t);
      payload.f32(float(lien.q.w));
      payload.f32(float(lien.q.x));
      payload.f32(float(lien.q.y));
      payload.f32(float(lien.q.z));
    }
    return trame_robot::encoder(trame_robot::FCT_CAMERA_CHAINE, payload.octets());
  }

  static std::string texteQuaternion(Quaternion const & q)
  {
    auto t = texteNumerique(4);
    t << "(" << q.w << " " << q.x << " " << q.y << " " << q.z << ")";
    return t.str();
  }

  static std::string ligneChaine(int id, Pose const & pose)
  {
    auto const liens = lienCameraAruco(pose);
    auto t = texteNumerique(1);
    t << "CHAINE/ARUCO " << id << " | Ar/C t=" << texteVecteur(liens.first.t, 4) << " m q="
      << texteQuaternion(liens.first.q) << " | C/Ar t=" << texteVecteur(liens.second.t, 4) << " m q="
      << texteQuaternion(liens.second.q) << (pose.ambigue ? " | ORIENTATION AMBIGUE" : "");
    return t.str();
  }

  static std::string texteVecteur(cv::Vec3d const & v, int precision)
  {
    auto t = texteNumerique(precision);
    t << "(" << v[0] << " " << v[1] << " " << v[2] << ")";
    return t.str();
  }

  static char const * nomEtat(trame_robot::EtatAruco etat)
  {
    switch (etat)
    {
    case trame_robot::EtatAruco::Ok: return "OK";
    case trame_robot::EtatAruco::SansCalibration: return "SANS_CALIBRATION";
    case trame_robot::EtatAruco::PoseInvalide: return "POSE_INVALIDE";
    default: return "AUCUN_MARQUEUR";
    }
  }

  static std::string ligneAruco(trame_robot::EtatAruco etat, int id, std::optional<Pose> const & pose,
                                double u, double v)
  {
    auto trame = texteNumerique(1);
    trame << "ARUCO " << id;
    if (pose)
    {
      auto const p = pose->origineCm();
      trame << " | DISTANCE " << pose->distanceCm() << " cm | POSITION X=" << p[0] << " Y=" << p[1] << " Z=" << p[2]
            << " cm | ANGLE " << angleDeg(p) << " deg | AXE_X " << texteVecteur(pose->axe(0), 2)
            << " AXE_Y " << texteVecteur(pose->axe(1), 2) << " AXE_Z " << texteVecteur(pose->axe(2), 2)
            << (pose->ambigue ? " | ORIENTATION AMBIGUE" : "");
    }
    else trame << " | DISTANCE NA";
    trame << std::setprecision(4) << " | IMAGE U=" << u << " V=" << v << " | ETAT " << nomEtat(etat);
    return trame.str();
  }

  static std::string ligneCamera(int id, VueCamera const & vue, bool ambigue)
  {
    auto trame = texteNumerique(1);
    auto const & c = vue.position;
    trame << "CAMERA/ARUCO " << id << " | POSITION X=" << c[0] << " Y=" << c[1] << " Z=" << c[2]
          << " cm | DIRECTION " << texteVecteur(vue.direction, 3) << " | DISTANCE " << vue.distance
          << " cm | AZIMUT " << vue.azimut << " ELEVATION " << vue.elevation << " INCIDENCE " << vue.incidence
          << " deg | VISE ";
    if (vue.pointVise) trame << "X=" << (*vue.pointVise)[0] << " Y=" << (*vue.pointVise)[1] << " cm";
    else trame << "NA";
    if (ambigue) trame << " | ORIENTATION AMBIGUE";
    return trame.str();
  }

  static std::string ligneOrientation(int id, VueCamera const & vue, bool ambigue)
  {
    auto trame = texteNumerique(1);
    trame << "ORIENTATION/ARUCO " << id << " | ROLL " << sansMoinsZero(vue.roll) << " deg | PITCH "
          << sansMoinsZero(vue.pitch) << " deg | YAW " << sansMoinsZero(vue.yaw) << " deg";
    auto quaternion = texteNumerique(4);
    quaternion << " | QUATERNION (" << vue.orientation.w << " " << vue.orientation.x << " "
               << vue.orientation.y << " " << vue.orientation.z << ")";
    trame << quaternion.str();
    if (ambigue) trame << " | ORIENTATION AMBIGUE";
    return trame.str();
  }

  void ecrireTerminal(Resultats const & resultats) const
  {
    auto const & marqueurs = resultats.marqueurs;
    bool aucun = true;
    for (std::size_t i = 0; i < marqueurs.ids.size(); ++i)
    {
      if (ID_ARUCO_CIBLE >= 0 && marqueurs.ids[i] != ID_ARUCO_CIBLE) continue;
      aucun = false;
      auto const & pose = marqueurs.poses[i];
      auto const uv = centreNormalise(marqueurs.coins[i], resultats.repere);
      LINFO(ligneAruco(etatPose(pose), marqueurs.ids[i], pose, uv.x, uv.y));
      if (pose)
      {
        VueCamera const vue(*pose);
        LINFO(ligneCamera(marqueurs.ids[i], vue, pose->ambigue));
        LINFO(ligneOrientation(marqueurs.ids[i], vue, pose->ambigue));
        LINFO(ligneChaine(marqueurs.ids[i], *pose));
      }
    }
    if (aucun) LINFO("ARUCO : aucun marqueur");
    PositionRobot p;
    {
      std::lock_guard<std::mutex> verrou(itsMutexRobot);
      p = itsRobot;
    }
    if (p.etat >= 0 && Horloge::now() - p.recu < std::chrono::seconds(1))
    {
      auto t = texteNumerique(3);
      t << "ROBOT (dsPIC) | TABLE EUROBOT : ETAT " << p.etat << " ARUCO " << p.id << " X " << p.x << " m Y " << p.y
        << " m THETA " << std::setprecision(1) << p.theta << " deg CAMERA Z " << std::setprecision(3) << p.cameraZ
        << " m | REPERE ARUCO : ETAT " << p.relEtat << " X " << p.relX << " m Y " << p.relY << " m THETA "
        << std::setprecision(1) << p.relTheta << " deg CAMERA Z " << std::setprecision(3) << p.relCameraZ
        << " m | ODO X " << std::setprecision(3) << p.odoX << " Y " << p.odoY << " THETA " << std::setprecision(1)
        << p.odoTheta << " deg";
      LINFO(t.str());
    }
  }

  void envoyerCouleursTexte(Couleurs const & couleurs)
  {
    auto const & compte = couleurs.nombres;
    for (std::size_t i = 0; i < compte.size(); ++i)
      if (compte[i] > 0 && compte[i] != itsNombrePrecedent[i])
      {
        jevois::Module::sendSerial(std::string("Couleur détécté : ") + NOMS[i]);
        jevois::Module::sendSerial(std::string("Nombre ") + NOMS[i] + " : " + std::to_string(compte[i]));
      }
    itsNombrePrecedent = compte;
  }

  std::string cadence(Horloge::time_point debut, bool pleinCadre)
  {
    auto const fin = Horloge::now();
    itsInstants.push_back(fin);
    if (itsInstants.size() > 31) itsInstants.pop_front();
    auto info = texteNumerique(1);
    double const duree = std::chrono::duration<double>(fin - itsInstants.front()).count();
    if (duree > 0.0) info << (itsInstants.size() - 1) / duree << " fps";
    else info << "-- fps";
    info << ", " << std::chrono::duration<double, std::milli>(fin - debut).count() << " ms ArUco "
         << (pleinCadre ? "plein cadre" : "suivi");
    return info.str();
  }

  std::shared_ptr<ArUco> itsArUco;
  cv::Matx33d itsHomographie;
  double itsDenomReference = 0.0, itsMargeHorizon = 0.0;

  cv::Mat itsBgr, itsHsv, itsRougeHaut;
  std::array<cv::Mat, 2> itsMasques;
  cv::Mat const itsNoyau = cv::getStructuringElement(cv::MORPH_RECT, {3, 3});
  std::array<int, 2> itsNombrePrecedent {};

  cv::Rect itsZone;
  cv::Size itsTailleZone;
  int itsIdZone = -1, itsDernierId = -1;
  unsigned itsImagesDepuisPleinCadre = 0;
  Horloge::time_point itsProchainEnvoi = Horloge::time_point::min();
  Horloge::time_point itsProchainTerminal = Horloge::time_point::min();
  std::deque<Horloge::time_point> itsInstants;

  std::map<int, std::pair<cv::Matx33d, Horloge::time_point>> itsOrientations; // dernière orientation par ID
  mutable std::mutex itsMutexRobot; // parseSerial() et l'affichage peuvent tourner dans des threads différents
  PositionRobot itsRobot;
  // Historique 1 s de l'orientation (quaternion) du marqueur de référence, pour la moyenne affichée.
  mutable std::deque<std::pair<Horloge::time_point, cv::Vec4d>> itsAngles; // quaternion (w, x, y, z)
  mutable int itsIdAngles = -1;
  bool itsCalibrationRecherchee = false;
  cv::Mat itsMatrice, itsDistorsion;
  bool itsFisheye = false; // calibration faite avec fishEye = true (objectif grand angle)
};

JEVOIS_REGISTER_MODULE(JauneRougeArUcoCpp);

