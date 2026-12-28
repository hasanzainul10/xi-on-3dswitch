/*
 * The layout of the data files the builder makes from the game
 * (tools/setup_3ds.py). Raise it when a converter's output changes so
 * that this app cannot read the files made before. The builder writes it
 * into the data's data.version, the app refuses data of another format,
 * and the update channel (tools/update3ds.py) tells the 3DS which format
 * a release needs, as the data cannot be downloaded with the app.
 */
#pragma once

#define XI_DATA_FORMAT 1
