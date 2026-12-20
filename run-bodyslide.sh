#!/bin/bash

set -eu

# This machine's settings stay out of git: local.env sets WX_BODYSLIDE_DATA_DIR (the game's BodySlide data
# folder) and anything else the app needs on this machine.
if [ -f local.env ]; then
    source ./local.env
fi
: "${WX_BODYSLIDE_DATA_DIR:?set it in local.env or the environment to the BodySlide data folder of the game}"

mkdir -p Release
(
    cd Release
    cmake .. -DCMAKE_BUILD_TYPE=Release
    make -j$(nproc)
)

export WX_BODYSLIDE_DATA_DIR
export WX_OUTFITSTUDIO_DATA_DIR="$WX_BODYSLIDE_DATA_DIR"

cp -xa res "$WX_BODYSLIDE_DATA_DIR"/
cp -xa Release/OutfitStudio "$WX_BODYSLIDE_DATA_DIR"/

./Release/BodySlide
