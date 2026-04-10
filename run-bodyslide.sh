#!/bin/bash

set -eu

(
    cd Release
    cmake --build . --config Release
)

export WX_BODYSLIDE_DATA_DIR="${WX_BODYSLIDE_DATA_DIR:?set it to the BodySlide data folder of the game}"
export WX_OUTFITSTUDIO_DATA_DIR="$WX_BODYSLIDE_DATA_DIR"

cp -xa res "$WX_BODYSLIDE_DATA_DIR"/

./Release/BodySlide
