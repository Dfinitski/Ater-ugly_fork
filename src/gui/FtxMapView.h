#pragma once

// ANAN fork build 1131 (operator, 24.12: "a map with the spots and the
// distances, like the reporter's map, but autonomous, in the empty lower part
// of the main window"): the map of the FTX mode, under the mode's waterfall in
// the FTX view (FtxView). Everybody heard on the band for the last minutes --
// the stations of the FT8 / FT4 / WSPR window or of the JS8 window, whichever
// is on -- on the map of the PSK Reporter window (MapDisplayWidget, the flat
// map), with the great-circle paths from my locator. The colours are those of
// the decodes' rows (JTDX); an older station fades. A click shows what it
// sent, a double click calls it (as a double click on its decode). No
// network but the map's tiles (OpenStreetMap, cached on disk).

#include "ftx/FtxMapStation.h"

#include <QHash>
#include <QPointer>
#include <QWidget>

#include <functional>

class QCheckBox;
class QLabel;
class QSpinBox;
class QTimer;

namespace AetherSDR {

class MapDisplayWidget;
class PskHeardMe;

class FtxMapView : public QWidget {
    Q_OBJECT

public:
    struct Source {
        std::function<QVector<FtxMapStation>(int)> stations;   // heard for the last N seconds
        std::function<bool(double&, double&, QString&)> home;  // my locator's place, my call
        std::function<void(const QString&)> call;              // a double click: that station called
        std::function<bool()> miles;                           // the distances in miles
        // ANAN fork build 1164: the band ("40m") and the mode ("FT8", "JS8")
        // of the window -- who hears me there (PskHeardMe)
        std::function<QString()> band;
        std::function<QString()> mode;
        bool js8 = false;
    };

    explicit FtxMapView(QWidget* parent = nullptr);
    ~FtxMapView() override;

    void setSource(const Source& source);

public slots:
    void refresh();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void saveSettings();

    MapDisplayWidget* m_map = nullptr;
    QSpinBox* m_minutes = nullptr;
    QCheckBox* m_paths = nullptr;
    QCheckBox* m_labels = nullptr;
    QCheckBox* m_terminator = nullptr;
    QCheckBox* m_dark = nullptr;
    QCheckBox* m_heardMe = nullptr;     // build 1164: who hears me (PSK Reporter)
    PskHeardMe* m_heard = nullptr;
    void updateLegend();
    QLabel* m_status = nullptr;
    QTimer* m_fade = nullptr;
    Source m_source;
    bool m_haveSource = false;
    bool m_homeSet = false;
    double m_homeLat = 0.0;
    double m_homeLon = 0.0;
    QString m_homeLabel;
    QHash<QString, QString> m_callByInfo;   // a marker's click text -> its call
};

}  // namespace AetherSDR
