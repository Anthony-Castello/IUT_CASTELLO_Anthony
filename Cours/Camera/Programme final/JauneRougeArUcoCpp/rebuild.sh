#!/bin/sh
set -e
cmake -S /jevoispro/modules/Testing/JauneRougeArUcoCpp -B /jevoispro/modules/Testing/JauneRougeArUcoCpp/build -DJEVOIS_HARDWARE=PRO -DJEVOIS_PLATFORM=ON -DJEVOIS_NATIVE=ON
JEVOIS_SRC_ROOT=none cmake --build /jevoispro/modules/Testing/JauneRougeArUcoCpp/build
cmake --install /jevoispro/modules/Testing/JauneRougeArUcoCpp/build
cd /jevoispro/modules/Testing/JauneRougeArUcoCpp/build && cpack && mkdir -p /jevoispro/debs && /bin/mv *.deb /jevoispro/debs/
