#!/bin/bash

set -eu

mkdir -p Release
(
    cd Release
    cmake .. -DCMAKE_BUILD_TYPE=Release
    cmake --build .
)

export WX_BODYSLIDE_DATA_DIR="${WX_BODYSLIDE_DATA_DIR:?set it to the BodySlide data folder of the game}"
export WX_OUTFITSTUDIO_DATA_DIR="$WX_BODYSLIDE_DATA_DIR"

cp -xa res "$WX_BODYSLIDE_DATA_DIR"/
cp -xa Release/OutfitStudio "$WX_BODYSLIDE_DATA_DIR"/

./Release/BodySlide
