// AetherSDR, build 1131: a station of the FTX map (gui/FtxMapView) -- what the
// FT8 / FT4 / WSPR window (FtPanel) and the JS8 window (Js8Panel) hand to the
// map under the waterfall: everybody heard on the band for the last minutes.
#ifndef FTXMAPSTATION_H
#define FTXMAPSTATION_H

#include <QDateTime>
#include <QString>
#include <QVector>

struct FtxMapStation
{
    // the colours of the decodes' rows (the rules of JTDX): a station one may call (CQ / QRZ /
    // the end of its QSO) -- a new country, a new country on this band, a new call, a new call
    // on this band, worked on this band already; calling me; anything else
    enum Kind { Other, NewCountry, NewCountryBand, NewCall, NewCallBand, Worked, ToMe };
    QString call, grid, country, message;
    double lat = 0, lon = 0;
    bool exact = false;         // the position from its locator (false: the centre of its country)
    double km = -1, az = -1;
    int snr = 0;
    int freq = 0;               // the audio frequency (Hz)
    QDateTime last;             // heard last (UTC)
    Kind kind = Other;
};

#endif
