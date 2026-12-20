#include "fontcatalog.h"

#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <algorithm>

namespace {

const QStringList &cjkLanguagePrefixes() {
    static const QStringList prefixes{"zh", "ja", "ko"};
    return prefixes;
}

// Close to Regular first, then lighter and heavier weights, then italics, so
// the faces people mean by the family name come first in each picker.
int styleRank(const QString &style) {
    const QString lower = style.toLower();
    if (lower == "regular" || lower == "roman")
        return 0;
    if (lower == "normal" || lower == "book")
        return 1;
    if (lower == "medium")
        return 2;
    if (lower == "semibold" || lower == "demibold")
        return 3;
    if (lower == "bold")
        return 4;
    if (lower == "demilight" || lower == "light")
        return 5;
    if (lower == "extralight" || lower == "ultralight")
        return 6;
    if (lower == "black" || lower == "heavy")
        return 7;
    if (lower == "thin" || lower == "hairline")
        return 8;
    return lower.contains("italic") || lower.contains("oblique") ? 10 : 9;
}

int preferredWideRank(const QString &family) {
    static const QStringList preferred{
        "noto sans cjk tc", "思源黑體 tw", "source han sans tw", "source han sans tc",
        "noto sans cjk hk", "noto sans cjk sc", "思源黑體 cn", "source han sans cn",
        "noto sans cjk jp", "noto sans cjk kr", "line seed tw", "maple mono nf cn",
        "microsoft yahei mono", "微软雅黑 consolas", "noto serif cjk tc", "思源宋體 tw",
    };
    const QString lower = family.toLower();
    for (int i = 0; i < preferred.size(); ++i)
        if (lower.contains(preferred.at(i)))
            return i;
    return preferred.size();
}

int preferredNarrowRank(const QString &family) {
    static const QStringList preferred{
        "monaco", "jetbrainsmono nerd font", "jetbrainsmono nf", "jetbrains mono",
        "liberation mono", "hackgen console", "hackgen", "fira code", "dejavu sans mono",
        "adwaita mono", "maple mono nf cn", "m+1code nerd font mono", "cascadia code",
        "iosevka", "iosevka term", "source code pro", "ubuntu mono",
    };
    const QString lower = family.toLower();
    for (int i = 0; i < preferred.size(); ++i)
        if (lower.contains(preferred.at(i)))
            return i;
    return preferred.size();
}

bool isCjk(const QString &languages) {
    for (const QString &tag : languages.split('|', Qt::SkipEmptyParts)) {
        for (const QString &prefix : cjkLanguagePrefixes())
            if (tag.startsWith(prefix))
                return true;
    }
    return false;
}

void addFace(QVector<FontFace> &faces, QSet<QString> &seen, const FontFace &face) {
    if (seen.contains(face.key()))
        return;
    seen.insert(face.key());
    faces.append(face);
}

} // namespace

QString fcListFormat() {
    return QStringLiteral("%{file}\t%{index}\t%{family}\t%{style}\t%{spacing}\t%{fontformat}\t%{lang}\n");
}

QVector<FontFace> parseFontList(const QString &output) {
    QVector<FontFace> faces;
    QSet<QString> seen;
    for (const QString &line : output.split('\n', Qt::SkipEmptyParts)) {
        const QStringList fields = line.split('\t');
        if (fields.size() < 7)
            continue;
        const QString format = fields.at(5).trimmed();
        if (format != "TrueType" && format != "CFF" && format != "CFF2")
            continue;
        FontFace face;
        face.file = fields.at(0).trimmed();
        face.index = fields.at(1).trimmed().toInt();
        face.family = fields.at(2).section(',', 0, 0).trimmed();
        face.style = fields.at(3).section(',', 0, 0).trimmed();
        if (face.file.isEmpty() || face.family.isEmpty())
            continue;
        if (face.style.isEmpty())
            face.style = "Regular";
        const QString spacing = fields.at(4).trimmed();
        face.mono = spacing == "90" || spacing == "100" || spacing == "110";
        face.cjk = isCjk(fields.at(6));
        addFace(faces, seen, face);
    }
    return faces;
}

QVector<FontFace> loadFontCatalog(QString *error) {
    QProcess process;
    process.start("fc-list", {"--format", fcListFormat()});
    if (!process.waitForStarted(5000)) {
        if (error)
            *error = "fc-list could not be started (is fontconfig installed?)";
        return {};
    }
    if (!process.waitForFinished(15000)) {
        process.kill();
        if (error)
            *error = "fc-list did not finish";
        return {};
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        if (error)
            *error = "fc-list failed: " + QString::fromUtf8(process.readAllStandardError()).trimmed();
        return {};
    }
    return parseFontList(QString::fromUtf8(process.readAllStandardOutput()));
}

namespace {

bool before(const FontFace &a, const FontFace &b, bool fitsA, bool fitsB, int preferredA, int preferredB) {
    if (fitsA != fitsB)
        return fitsA;
    if (preferredA != preferredB)
        return preferredA < preferredB;
    // Keep a family's faces together, regular weights first, before moving to
    // the next family.
    const QString familyA = a.family.toLower(), familyB = b.family.toLower();
    if (familyA != familyB)
        return familyA < familyB;
    const int styleA = styleRank(a.style), styleB = styleRank(b.style);
    if (styleA != styleB)
        return styleA < styleB;
    const QString faceA = a.style.toLower(), faceB = b.style.toLower();
    if (faceA != faceB)
        return faceA < faceB;
    if (a.file != b.file)
        return a.file < b.file;
    return a.index < b.index;
}

} // namespace

QVector<FontFace> orderedForWide(const QVector<FontFace> &faces) {
    QVector<FontFace> ordered = faces;
    std::stable_sort(ordered.begin(), ordered.end(), [](const FontFace &a, const FontFace &b) {
        return before(a, b, a.cjk, b.cjk, preferredWideRank(a.family), preferredWideRank(b.family));
    });
    return ordered;
}

QVector<FontFace> orderedForNarrow(const QVector<FontFace> &faces) {
    QVector<FontFace> ordered = faces;
    std::stable_sort(ordered.begin(), ordered.end(), [](const FontFace &a, const FontFace &b) {
        return before(a, b, a.mono, b.mono, preferredNarrowRank(a.family), preferredNarrowRank(b.family));
    });
    return ordered;
}

QString suggestedFamily(const FontFace &wide, const FontFace &narrow) {
    if (wide.family.isEmpty() || narrow.family.isEmpty())
        return {};
    return wide.family + " + " + narrow.family + " Mix";
}

QString pythonInterpreter() {
    if (QFileInfo("/usr/bin/python3").isExecutable())
        return "/usr/bin/python3";
    return "python3";
}
