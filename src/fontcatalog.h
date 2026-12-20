#pragma once

#include <QString>
#include <QVector>

// One scalable face that fontconfig knows about: a family and style, and the
// file and collection index to open it from.
struct FontFace {
    QString family;
    QString style;
    QString file;
    int index = 0;
    bool cjk = false;
    bool mono = false;

    QString key() const { return file + "#" + QString::number(index); }
    QString label() const { return family + " · " + style; }
};

// Parses `fc-list` output with the format from fcListFormat(). Bitmap fonts
// (PCF and friends) are dropped because they cannot be opened as outlines.
QVector<FontFace> parseFontList(const QString &output);

// The `--format` fc-list should be given, one tab-separated field per column:
// file, index, family, style, spacing, fontformat, lang.
QString fcListFormat();

// Runs fc-list synchronously; for the CLI. The GUI loads the list through
// QProcess and parses it with parseFontList instead.
QVector<FontFace> loadFontCatalog(QString *error = nullptr);

// Candidates for the wide (2-cell) and narrow (1-cell) pickers: a font that
// fits the role, then one with a regular-looking weight, then preferred
// families, first, and by name after that.
QVector<FontFace> orderedForWide(const QVector<FontFace> &faces);
QVector<FontFace> orderedForNarrow(const QVector<FontFace> &faces);

QString suggestedFamily(const FontFace &wide, const FontFace &narrow);

// The Python that carries fontTools: the system one on Arch, where
// python-fonttools installs, falling back to whatever python3 is on PATH.
QString pythonInterpreter();
