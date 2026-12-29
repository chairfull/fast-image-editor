#pragma once
#include <QImage>
#include <QString>
#include <QStringList>
#include "core.h"

struct GuiOptions {
    QStringList files;
    bool kitbash = false;
    QString addLayerDoc, addLayerImg;
    QString screenshot;
    QString openSymbol;
    bool benchBoot = false;
    bool benchSharp = false; // first frame + sharp viewport + pan-sharp
    QString screenshotDrop; // show drop popup for this file in screenshot
    bool crunchReport = false;
    qint64 startMs = 0;
};
int runGui(const GuiOptions &opts);
// GPU filter-chain timing via offscreen GL; returns false + err if no GL.
bool benchGpuFilter(const QImage &img, const QVector<pp::Filter> &filters,
                    double *msPerRun, QString *err, int runs = 20);
