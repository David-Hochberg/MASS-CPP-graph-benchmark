#!/bin/sh
set -eu

MASS_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)"
INCLUDES="-I$MASS_DIR/source -I$MASS_DIR/ubuntu/ssh2/include"
LIBS="-L$MASS_DIR/ubuntu -lmass -L$MASS_DIR/ubuntu/ssh2/lib -lssh2"

g++ -std=c++20 -Wall -Wextra -DBUILD_PLACE trianglecount-place.cpp \
   $INCLUDES -shared -fPIC -o Vertex
g++ -std=c++20 -Wall -Wextra -DBUILD_MAIN trianglecount-place.cpp \
    $INCLUDES $LIBS -o main