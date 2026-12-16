#!/bin/sh
set -eu

MASS_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)"
INCLUDES="-I$MASS_DIR/source -I$MASS_DIR/ubuntu/ssh2/include"
LIBS="-L$MASS_DIR/ubuntu -lmass -L$MASS_DIR/ubuntu/ssh2/lib -lssh2"

if [[ $# -eq 1 && $1 == "-sanitize" ]]; then
    g++ -fsanitize=address -g -std=c++20 -Wall -Wextra -DBUILD_PLACE labelpropagation-place.cpp \
        $INCLUDES -shared -fPIC -o Vertex
    g++ -fsanitize=address -g -std=c++20 -Wall -Wextra -DBUILD_MAIN labelpropagation-place.cpp \
        $INCLUDES $LIBS -o main
    exit 1
fi

g++ -std=c++20 -Wall -Wextra -DBUILD_PLACE labelpropagation-place.cpp \
    $INCLUDES -shared -fPIC -o Vertex
g++ -std=c++20 -Wall -Wextra -DBUILD_MAIN labelpropagation-place.cpp \
    $INCLUDES $LIBS -o main