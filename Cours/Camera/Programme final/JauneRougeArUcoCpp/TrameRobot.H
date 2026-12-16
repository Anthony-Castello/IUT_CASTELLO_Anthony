// TrameRobot.H - trames binaires au format du protocole UART du robot (dsPIC).
//
// Format identique à UartEncodeAndSendMessage() côté robot :
//   0xFE | fonction (MSB, LSB) | longueur payload (MSB, LSB) | payload | checksum
//   checksum = XOR de tous les octets précédents, 0xFE compris.
// Les float sont en IEEE 754 32 bits little-endian, comme getFloatFromBytes() du robot.
//
// Ce fichier ne dépend ni de JeVois ni d'OpenCV pour pouvoir être testé sur PC.

#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace trame_robot
{
constexpr std::uint8_t DEBUT_TRAME = 0xFE;

// Codes fonction. A garder identiques à Camera.h côté robot.
constexpr std::uint16_t FCT_CAMERA_ARUCO = 0x0090;
constexpr std::uint16_t FCT_CAMERA_COULEURS = 0x0091;
constexpr std::uint16_t FCT_CAMERA_ARUCO_AXES = 0x0092; // repère x, y, z du marqueur vu par la caméra
constexpr std::uint16_t FCT_CAMERA_VECTEUR = 0x0093;    // caméra vue depuis le marqueur
constexpr std::uint16_t FCT_CAMERA_CHAINE = 0x0094;     // liens Ar/C et C/Ar pour le chaînage de quaternions

// Octet 0 de la trame ArUco.
enum class EtatAruco : std::uint8_t
{
  Ok = 0,              // pose valide : distance, X, Y, Z, angle renseignés
  SansCalibration = 1, // marqueur vu, pas de fichier de calibration : seuls U, V sont valides
  PoseInvalide = 2,    // marqueur vu, solvePnP a échoué : seuls U, V sont valides
  AucunMarqueur = 3    // rien de visible : id = 0xFFFF, mesures à 0
};

constexpr std::size_t TAILLE_ARUCO = 32;
constexpr std::size_t TAILLE_COULEURS = 28;
constexpr std::size_t TAILLE_ARUCO_AXES = 56;
constexpr std::size_t TAILLE_VECTEUR = 80;
constexpr std::size_t TAILLE_CHAINE = 60;

class Payload
{
public:
  void u8(std::uint8_t v) { itsOctets.push_back(v); }

  void u16(std::uint16_t v)
  {
    u8(std::uint8_t(v & 0xFF));
    u8(std::uint8_t(v >> 8));
  }

  void f32(float v)
  {
    static_assert(sizeof(float) == 4, "float 32 bits attendu");
    std::uint32_t bits;
    std::memcpy(&bits, &v, 4);
    for (int i = 0; i < 4; ++i) u8(std::uint8_t(bits >> (8 * i)));
  }

  std::vector<std::uint8_t> const & octets() const { return itsOctets; }

private:
  std::vector<std::uint8_t> itsOctets;
};

inline std::string encoder(std::uint16_t fonction, std::vector<std::uint8_t> const & payload)
{
  std::uint16_t const longueur = std::uint16_t(payload.size());
  std::string trame;
  trame.reserve(payload.size() + 6);
  trame.push_back(char(DEBUT_TRAME));
  trame.push_back(char(fonction >> 8));
  trame.push_back(char(fonction & 0xFF));
  trame.push_back(char(longueur >> 8));
  trame.push_back(char(longueur & 0xFF));
  for (std::uint8_t o : payload) trame.push_back(char(o));

  std::uint8_t checksum = 0;
  for (char c : trame) checksum ^= std::uint8_t(c);
  trame.push_back(char(checksum));
  return trame;
}
} // namespace trame_robot
