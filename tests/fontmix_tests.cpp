#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "cli.h"
#include "fontcatalog.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

FontFace face(const QString &family, const QString &style, const QString &file, int index, bool cjk,
              bool mono) {
    FontFace f;
    f.family = family;
    f.style = style;
    f.file = file;
    f.index = index;
    f.cjk = cjk;
    f.mono = mono;
    return f;
}

// Saves the environment variables a test changes, and puts them back after,
// so nothing leaks from one test to the next or touches the user's fonts.
struct TestEnvironment {
    QList<QPair<QByteArray, QByteArray>> saved;

    void set(const char *name, const QByteArray &value) {
        saved.append({QByteArray(name), qgetenv(name)});
        qputenv(name, value);
    }

    ~TestEnvironment() {
        for (const auto &entry : saved) {
            if (entry.second.isNull())
                qunsetenv(entry.first.constData());
            else
                qputenv(entry.first.constData(), entry.second);
        }
    }
};

// A minimal fontconfig configuration in a temp home: it scans only the temp
// fonts directory, reads the app's generated conf.d, and caches there, so a
// mix test never waits on or depends on the machine's own font collection.
QByteArray minimalFontConfig(const QString &root, const QString &configPath) {
    return QString("<?xml version=\"1.0\"?>\n"
                   "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
                   "<fontconfig>\n"
                   "  <dir>%1/data/fonts</dir>\n"
                   "  <include ignore_missing=\"yes\">%2</include>\n"
                   "  <cachedir>%1/cache/fontconfig</cachedir>\n"
                   "</fontconfig>\n")
        .arg(root, configPath)
        .toUtf8();
}

// Builds two tiny TrueType fonts with the same UPM and a 1000-unit CJK cell:
// the wide one has 中 and 文 at 1000 plus a half-width A, the narrow one has
// A, B and space at 600, so the mixer has something real to scale and install.
bool makeSyntheticFonts(const QString &widePath, const QString &narrowPath, QString *error) {
    const char *script = R"PY(
import sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

def box(pen, x0, y0, x1, y1):
    pen.moveTo((x0, y0))
    pen.lineTo((x0, y1))
    pen.lineTo((x1, y1))
    pen.lineTo((x1, y0))
    pen.closePath()

def box_glyph(adv, inset, top):
    pen = TTGlyphPen(None)
    box(pen, inset, 0, adv - inset, top)
    return pen.glyph()

def make(path, upm, family, entries):
    fb = FontBuilder(upm, isTTF=True)
    names = ['.notdef'] + [name for name, cp, adv in entries]
    fb.setupGlyphOrder(names)
    fb.setupCharacterMap({cp: name for name, cp, adv in entries})
    glyf = {'.notdef': box_glyph(upm // 2, 20, upm * 7 // 10)}
    metrics = {'.notdef': (upm // 2, 0)}
    for name, cp, adv in entries:
        glyf[name] = box_glyph(adv, adv // 10, upm * 7 // 10)
        metrics[name] = (adv, 0)
    fb.setupGlyf(glyf)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=upm * 8 // 10, descent=-(upm // 5))
    fb.setupNameTable({'familyName': family, 'styleName': 'Regular',
                       'psName': family.replace(' ', '') + '-Regular'})
    fb.setupOS2(sTypoAscender=upm * 8 // 10, sTypoDescender=-(upm // 5), sTypoLineGap=0,
                usWinAscent=upm * 8 // 10, usWinDescent=upm // 5,
                sxHeight=upm // 2, sCapHeight=upm * 7 // 10)
    fb.setupPost(isFixedPitch=0)
    fb.save(path)

make(sys.argv[1], 1000, 'Test Wide', [
    ('uni4E2D', 0x4E2D, 1000),
    ('uni6587', 0x6587, 1000),
    ('A', 0x41, 520),
])
make(sys.argv[2], 1000, 'Test Narrow', [
    ('A', 0x41, 600),
    ('B', 0x42, 600),
    ('space', 0x20, 600),
])
)PY";
    QProcess python;
    python.start(pythonInterpreter(), {"-c", QString::fromLatin1(script), widePath, narrowPath});
    if (!python.waitForStarted(5000)) {
        if (error)
            *error = "python could not be started";
        return false;
    }
    if (!python.waitForFinished(60000) || python.exitStatus() != QProcess::NormalExit
        || python.exitCode() != 0) {
        if (error)
            *error = QString::fromUtf8(python.readAllStandardError()).trimmed();
        return false;
    }
    return QFileInfo::exists(widePath) && QFileInfo::exists(narrowPath);
}

// Reads back what fontTools sees in the mixed font, as one JSON object.
QJsonObject inspectFont(const QString &path, QString *error) {
    const char *script = R"PY(
import json, sys
from fontTools.ttLib import TTFont
f = TTFont(sys.argv[1])
cmap = f.getBestCmap()
print(json.dumps({
    'upm': f['head'].unitsPerEm,
    'fixed': f['post'].isFixedPitch,
    'panose': f['OS/2'].panose.bProportion,
    'zhong': f['hmtx'][cmap[0x4E2D]][0],
    'wen': f['hmtx'][cmap[0x6587]][0],
    'A': f['hmtx'][cmap[0x41]][0],
    'B': f['hmtx'][cmap[0x42]][0],
    'space': f['hmtx'][cmap[0x20]][0],
    'families': f['name'].getDebugName(1),
}))
)PY";
    QProcess python;
    python.start(pythonInterpreter(), {"-c", QString::fromLatin1(script), path});
    if (!python.waitForFinished(30000) || python.exitStatus() != QProcess::NormalExit
        || python.exitCode() != 0) {
        if (error)
            *error = QString::fromUtf8(python.readAllStandardError()).trimmed();
        return {};
    }
    return QJsonDocument::fromJson(python.readAllStandardOutput()).object();
}

} // namespace

class FontMixTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void parsesFcList() {
        const QString output = QStringList{
            "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc\t3\tNoto Sans CJK TC,Noto Sans CJK TC Regular\tRegular\t\tCFF\tja|ko|zh-tw",
            "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf\t0\tJetBrains Mono,JetBrains Mono Regular\tRegular\t100\tTrueType\ten",
            "/usr/share/fonts/wenquanyi/wenquanyi_11pt.pcf\t0\tWenQuanYi Bitmap\tRegular\t\tPCF\tzh-tw",
            "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf\t0\tJetBrains Mono\tRegular\t100\tTrueType\ten",
            "/usr/share/fonts/other/Thin.ttf\t0\tSome Font\tThin,Regular\t\tTrueType\tde",
            "short\tline",
        }.join('\n');

        const QVector<FontFace> faces = parseFontList(output);
        QCOMPARE(faces.size(), 3);
        QCOMPARE(faces.at(0).family, QString("Noto Sans CJK TC"));
        QCOMPARE(faces.at(0).style, QString("Regular"));
        QCOMPARE(faces.at(0).index, 3);
        QVERIFY(faces.at(0).cjk);
        QVERIFY(!faces.at(0).mono);
        QCOMPARE(faces.at(0).key(), QString("/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc#3"));

        QCOMPARE(faces.at(1).family, QString("JetBrains Mono"));
        QVERIFY(!faces.at(1).cjk);
        QVERIFY(faces.at(1).mono);

        // A face without lang is neither CJK nor mono, and the style keeps
        // its first alias. Duplicates of the same file and index are dropped.
        QCOMPARE(faces.at(2).family, QString("Some Font"));
        QCOMPARE(faces.at(2).style, QString("Thin"));
        QVERIFY(!faces.at(2).cjk);
        QVERIFY(!faces.at(2).mono);
    }

    void ordersWideAndNarrowCandidates() {
        const QVector<FontFace> faces{
            face("Noto Sans CJK TC", "Regular", "/f/note.ttf", 0, true, false),
            face("Noto Sans CJK TC", "Bold", "/f/note.ttf", 1, true, false),
            face("思源黑體 TW", "Regular", "/f/source.otf", 0, true, false),
            face("Random CJK", "Regular", "/f/random.ttf", 0, true, false),
            face("JetBrainsMono Nerd Font", "Regular", "/f/jb.ttf", 0, false, true),
            face("JetBrainsMono Nerd Font", "Bold", "/f/jb.ttf", 1, false, true),
            face("Liberation Mono", "Regular", "/f/lib.ttf", 0, false, true),
            face("Some Sans", "Regular", "/f/sans.ttf", 0, false, false),
        };

        const QVector<FontFace> wide = orderedForWide(faces);
        QCOMPARE(wide.first().family, QString("Noto Sans CJK TC"));
        QCOMPARE(wide.first().style, QString("Regular"));
        QCOMPARE(wide.at(1).style, QString("Bold"));
        QCOMPARE(wide.at(2).family, QString("思源黑體 TW"));
        QCOMPARE(wide.at(3).family, QString("Random CJK"));
        QCOMPARE(wide.last().family, QString("Some Sans"));

        const QVector<FontFace> narrow = orderedForNarrow(faces);
        QCOMPARE(narrow.first().family, QString("JetBrainsMono Nerd Font"));
        QCOMPARE(narrow.first().style, QString("Regular"));
        QCOMPARE(narrow.at(1).style, QString("Bold"));
        QCOMPARE(narrow.at(2).family, QString("Liberation Mono"));
        // Non-mono faces come last, the CJK wide families after the Latin
        // ones here only because of their family names' sort order.
        QCOMPARE(narrow.last().family, QString("思源黑體 TW"));
    }

    void picksDefaultsAndSuggestsFamily() {
        const FontFace noto = face("Noto Sans CJK TC", "Regular", "/f/noto.ttc", 3, true, false);
        const FontFace source = face("思源黑體 TW", "Regular", "/f/source.otf", 0, true, false);
        const FontFace jetbrains = face("JetBrainsMono Nerd Font", "Regular", "/f/jb.ttf", 0, false, true);
        const FontFace liberation = face("Liberation Mono", "Regular", "/f/lib.ttf", 0, false, true);

        Backend backend(QVector<FontFace>{liberation, source, jetbrains, noto});
        QVERIFY(backend.fontsReady());
        QCOMPARE(backend.wideKey(), noto.key());
        QCOMPARE(backend.narrowKey(), jetbrains.key());
        QCOMPARE(backend.wideLabel(), QString("Noto Sans CJK TC · Regular"));
        QCOMPARE(backend.family(), QString("Noto Sans CJK TC + JetBrainsMono Nerd Font Mix"));
        QVERIFY(backend.canMix());

        // A new pick re-suggests the name, until the user edits it themselves.
        backend.selectNarrow(liberation.key());
        QCOMPARE(backend.narrowKey(), liberation.key());
        QCOMPARE(backend.family(), QString("Noto Sans CJK TC + Liberation Mono Mix"));
        backend.setFamily("My Own Mix");
        backend.selectWide(source.key());
        QCOMPARE(backend.family(), QString("My Own Mix"));
        QVERIFY(backend.canMix());

        // A blank family name is reported instead of silently falling back to
        // a different suggested name.
        backend.setFamily("   ");
        backend.mix();
        QVERIFY(backend.error().contains("Enter a family name"));
        QVERIFY(!backend.busy());

        // An empty catalog has nothing to mix.
        Backend empty(QVector<FontFace>{});
        QVERIFY(empty.fontsReady());
        QVERIFY(!empty.canMix());
        QVERIFY(empty.wideKey().isEmpty());
        QCOMPARE(empty.wideLabel(), QString());
    }

    void payloadCarriesChosenFaces() {
        const FontFace wide = face("Noto Sans CJK TC", "Regular", "/fonts/noto.ttc", 3, true, false);
        const FontFace narrow = face("Liberation Mono", "Regular", "/fonts/lib.ttf", 0, false, true);
        Backend backend(QVector<FontFace>{wide, narrow});
        const QJsonObject payload = QJsonDocument::fromJson(backend.payloadFor(wide, narrow, "  Custom Mix  ")).object();
        QCOMPARE(payload.value("name").toString(), QString("Custom Mix"));
        const QJsonObject wideObject = payload.value("wide").toObject();
        QCOMPARE(wideObject.value("file").toString(), QString("/fonts/noto.ttc"));
        QCOMPARE(wideObject.value("index").toInt(), 3);
        QCOMPARE(wideObject.value("family").toString(), QString("Noto Sans CJK TC"));
        const QJsonObject narrowObject = payload.value("narrow").toObject();
        QCOMPARE(narrowObject.value("file").toString(), QString("/fonts/lib.ttf"));
        QCOMPARE(narrowObject.value("index").toInt(), 0);
        QCOMPARE(narrowObject.value("style").toString(), QString("Regular"));
    }

    void mixInstallsFontForFontconfigSpacing100() {
        QTemporaryDir dir;
        const QString widePath = dir.filePath("wide.ttf");
        const QString narrowPath = dir.filePath("narrow.ttf");
        QString error;
        QVERIFY2(makeSyntheticFonts(widePath, narrowPath, &error), qPrintable(error));
        for (const char *sub : {"home", "data", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));

        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        const QString configFile = dir.filePath("fonts.conf");
        QVERIFY(write(configFile, minimalFontConfig(dir.path(), dir.filePath("config/fontconfig/conf.d"))));
        environment.set("FONTCONFIG_FILE", configFile.toUtf8());

        const FontFace wide = face("Test Wide", "Regular", widePath, 0, true, false);
        const FontFace narrow = face("Test Narrow", "Regular", narrowPath, 0, false, true);
        Backend backend(QVector<FontFace>{wide, narrow});
        backend.setFamily("Font Mix Test Family");

        QSignalSpy progressSpy(&backend, &Backend::progressChanged);
        QVERIFY(!backend.busy());
        backend.mix();
        QVERIFY(backend.busy());
        QVERIFY(!backend.canMix());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 120000);
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));
        QVERIFY(progressSpy.count() > 0);

        QCOMPARE(backend.resultFamily(), QString("Font Mix Test Family"));
        QCOMPARE(backend.resultSpacing(), 100);
        QCOMPARE(backend.progress(), 100);
        QCOMPARE(backend.stage(), QString("done"));
        QVERIFY(backend.canMix());
        QVERIFY(QFileInfo::exists(backend.resultPath()));
        QVERIFY(backend.resultPath().startsWith(dir.filePath("data/fonts/fontmix")));
        QCOMPARE(backend.previewFamily(), QString("Font Mix Test Family"));

        // The scan rule that tells fontconfig this dual-width font is spacing 100.
        const QString rulePath = dir.filePath("config/fontconfig/conf.d/99-fontmix-fontmixtestfamily-regular.conf");
        QVERIFY2(QFileInfo::exists(rulePath), qPrintable(rulePath));
        QFile rule(rulePath);
        QVERIFY(rule.open(QIODevice::ReadOnly));
        const QString ruleText = QString::fromUtf8(rule.readAll());
        QVERIFY(ruleText.contains("<string>Font Mix Test Family</string>"));
        QVERIFY(ruleText.contains("<int>100</int>"));

        // fontconfig itself reports the new family at spacing 100.
        QProcess fcList;
        fcList.start("fc-list", {"--format", "%{file}\t%{spacing}\t%{family}\n"});
        QVERIFY(fcList.waitForFinished(30000));
        QCOMPARE(fcList.exitCode(), 0);
        const QString listing = QString::fromUtf8(fcList.readAllStandardOutput());
        const QString target = QFileInfo(backend.resultPath()).canonicalFilePath();
        bool found = false;
        for (const QString &line : listing.split('\n', Qt::SkipEmptyParts)) {
            const QStringList fields = line.split('\t');
            if (fields.size() >= 3 && QFileInfo(fields.at(0)).canonicalFilePath() == target) {
                QCOMPARE(fields.at(1), QString("100"));
                QVERIFY(fields.at(2).contains("Font Mix Test Family"));
                found = true;
            }
        }
        QVERIFY2(found, qPrintable(listing));

        // The font's own metrics are a true 2:1 grid, marked monospaced.
        QJsonObject inspected = inspectFont(backend.resultPath(), &error);
        QVERIFY2(!inspected.isEmpty(), qPrintable(error));
        QCOMPARE(inspected.value("upm").toInt(), 1000);
        QCOMPARE(inspected.value("fixed").toInt(), 1);
        QCOMPARE(inspected.value("panose").toInt(), 9);
        QCOMPARE(inspected.value("zhong").toInt(), 1000);
        QCOMPARE(inspected.value("wen").toInt(), 1000);
        QCOMPARE(inspected.value("A").toInt(), 500);
        QCOMPARE(inspected.value("B").toInt(), 500);
        QCOMPARE(inspected.value("space").toInt(), 500);
        QCOMPARE(inspected.value("families").toString(), QString("Font Mix Test Family"));

        // A file that only looks like a crash-leftover backup is not deleted
        // by name alone; cleanup only touches what a transaction can verify.
        const QString strangerBackup =
            dir.filePath("data/fonts/fontmix/.FontMixTestFamily-Regular.otf.0123456789abcdef.bak");
        QVERIFY(write(strangerBackup, "not Font Mix's backup"));

        // Re-mixing the same family replaces only Font Mix's own output and
        // leaves no staging files behind.
        backend.mix();
        QVERIFY(backend.busy());
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 120000);
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));
        QCOMPARE(backend.resultFamily(), QString("Font Mix Test Family"));
        QCOMPARE(backend.resultSpacing(), 100);
        const QStringList fontEntries = QDir(dir.filePath("data/fonts/fontmix")).entryList(QDir::Files | QDir::Hidden);
        for (const QString &name : fontEntries)
            QVERIFY2(!name.contains(".tmp"), qPrintable(name));
        const QStringList configEntries =
            QDir(dir.filePath("config/fontconfig/conf.d")).entryList(QDir::Files | QDir::Hidden);
        for (const QString &name : configEntries)
            QVERIFY2(!name.contains(".tmp"), qPrintable(name));
        QVERIFY2(QFileInfo::exists(strangerBackup), qPrintable(strangerBackup));

        // Another family that would land on the same final path does not
        // replace the existing generated family.
        backend.setFamily("FontMixTestFamily");
        backend.mix();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
        QVERIFY2(backend.error().contains("already exists and was not generated by Font Mix"),
                 qPrintable(backend.error()));
        inspected = inspectFont(backend.resultPath().isEmpty() ? dir.filePath("data/fonts/fontmix/FontMixTestFamily-Regular.otf")
                                                               : backend.resultPath(),
                                &error);
        QVERIFY2(!inspected.isEmpty(), qPrintable(error));
        QCOMPARE(inspected.value("families").toString(), QString("Font Mix Test Family"));
    }

    void mixRefusesToOverwriteUnownedPaths() {
        QTemporaryDir dir;
        const QString widePath = dir.filePath("wide.ttf");
        const QString narrowPath = dir.filePath("narrow.ttf");
        QString error;
        QVERIFY2(makeSyntheticFonts(widePath, narrowPath, &error), qPrintable(error));
        for (const char *sub : {"home", "data", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));
        const QString fontsDir = dir.filePath("data/fonts/fontmix");
        const QString configDir = dir.filePath("config/fontconfig/conf.d");
        QVERIFY(QDir().mkpath(fontsDir));
        QVERIFY(QDir().mkpath(configDir));

        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        const QString configFile = dir.filePath("fonts.conf");
        QVERIFY(write(configFile, minimalFontConfig(dir.path(), configDir)));
        environment.set("FONTCONFIG_FILE", configFile.toUtf8());

        const FontFace wide = face("Test Wide", "Regular", widePath, 0, true, false);
        const FontFace narrow = face("Test Narrow", "Regular", narrowPath, 0, false, true);
        const QString outPath = fontsDir + "/FontMixTestFamily-Regular.otf";
        const QString rulePath = configDir + "/99-fontmix-fontmixtestfamily-regular.conf";

        // A symbolic link at the output path is refused and its target is left
        // untouched.
        const QString victim = dir.filePath("victim.txt");
        QVERIFY(write(victim, "keep me"));
        QVERIFY(QFile::link(victim, outPath));
        {
            Backend backend(QVector<FontFace>{wide, narrow});
            backend.setFamily("Font Mix Test Family");
            backend.mix();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
            QVERIFY2(backend.error().contains("symbolic link"), qPrintable(backend.error()));
        }
        QFile victimFile(victim);
        QVERIFY(victimFile.open(QIODevice::ReadOnly));
        QCOMPARE(victimFile.readAll(), QByteArray("keep me"));
        QVERIFY(QFileInfo(outPath).isSymLink());
        QVERIFY(!QFileInfo::exists(rulePath));
        QVERIFY(QFile::remove(outPath));

        // A pre-existing regular file at the font path is not overwritten.
        QVERIFY(write(outPath, "someone else's font"));
        {
            Backend backend(QVector<FontFace>{wide, narrow});
            backend.setFamily("Font Mix Test Family");
            backend.mix();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
            QVERIFY2(backend.error().contains("was not generated by Font Mix"), qPrintable(backend.error()));
        }
        QFile existingFont(outPath);
        QVERIFY(existingFont.open(QIODevice::ReadOnly));
        QCOMPARE(existingFont.readAll(), QByteArray("someone else's font"));
        QVERIFY(QFile::remove(outPath));

        // A user's own file at the scan-rule path is protected too, and no
        // font is written when that check fails.
        QVERIFY(write(rulePath, "user's own config"));
        {
            Backend backend(QVector<FontFace>{wide, narrow});
            backend.setFamily("Font Mix Test Family");
            backend.mix();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
            QVERIFY2(backend.error().contains("fontconfig file"), qPrintable(backend.error()));
            QVERIFY2(backend.error().contains("was not generated by Font Mix"), qPrintable(backend.error()));
        }
        QFile existingRule(rulePath);
        QVERIFY(existingRule.open(QIODevice::ReadOnly));
        QCOMPARE(existingRule.readAll(), QByteArray("user's own config"));
        QVERIFY(!QFileInfo::exists(outPath));
    }

    void catalogOutputIsBounded() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("bin"));
        const QString fake = dir.filePath("bin/fc-list");
        QVERIFY(write(fake, "#!/bin/sh\nhead -c 17000000 /dev/zero | tr '\\0' 'x'\n"));
        QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        TestEnvironment environment;
        environment.set("PATH", (dir.filePath("bin") + ":" + QString::fromLocal8Bit(qgetenv("PATH"))).toUtf8());
        Backend backend;
        QTRY_VERIFY_WITH_TIMEOUT(backend.fontsReady(), 15000);
        QVERIFY2(backend.catalogError().contains("too much output"), qPrintable(backend.catalogError()));
        QVERIFY(backend.wideFonts().isEmpty());
    }

    void cliCatalogIsBounded() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("bin"));
        const QString fake = dir.filePath("bin/fc-list");
        QVERIFY(write(fake, "#!/bin/sh\nhead -c 17000000 /dev/zero | tr '\\0' 'x'\n"));
        QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        TestEnvironment environment;
        environment.set("PATH", (dir.filePath("bin") + ":" + QString::fromLocal8Bit(qgetenv("PATH"))).toUtf8());
        QString error;
        const QVector<FontFace> faces = loadFontCatalog(&error);
        QVERIFY(faces.isEmpty());
        QVERIFY2(error.contains("too much output"), qPrintable(error));
    }

    void cliMixUsesBoundedRunner() {
        QTemporaryDir dir;
        for (const char *sub : {"home", "data/fonts", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));
        const QString widePath = dir.filePath("data/fonts/wide.ttf");
        const QString narrowPath = dir.filePath("data/fonts/narrow.ttf");
        QString error;
        QVERIFY2(makeSyntheticFonts(widePath, narrowPath, &error), qPrintable(error));
        const QString configDir = dir.filePath("config/fontconfig/conf.d");
        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        const QString configFile = dir.filePath("fonts.conf");
        QVERIFY(write(configFile, minimalFontConfig(dir.path(), configDir)));
        environment.set("FONTCONFIG_FILE", configFile.toUtf8());

        const int exitCode = runCli({"fontmix", "mix", "--wide", "Test Wide", "--narrow", "Test Narrow",
                                     "--name", "CLI Mix Test Family", "--json"});
        QCOMPARE(exitCode, 0);
        const QString outPath = dir.filePath("data/fonts/fontmix/CLIMixTestFamily-Regular.otf");
        QVERIFY2(QFileInfo::exists(outPath), qPrintable(outPath));
        QVERIFY(QFileInfo::exists(configDir + "/99-fontmix-climixtestfamily-regular.conf"));
        const QJsonObject inspected = inspectFont(outPath, &error);
        QVERIFY2(!inspected.isEmpty(), qPrintable(error));
        QCOMPARE(inspected.value("families").toString(), QString("CLI Mix Test Family"));
    }

    void mixerBoundsInnerHelperOutput() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("bin"));
        for (const char *sub : {"home", "data/fonts", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));
        const QString widePath = dir.filePath("data/fonts/wide.ttf");
        const QString narrowPath = dir.filePath("data/fonts/narrow.ttf");
        QString error;
        QVERIFY2(makeSyntheticFonts(widePath, narrowPath, &error), qPrintable(error));
        const QString configDir = dir.filePath("config/fontconfig/conf.d");
        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        const QString configFile = dir.filePath("fonts.conf");
        QVERIFY(write(configFile, minimalFontConfig(dir.path(), configDir)));
        environment.set("FONTCONFIG_FILE", configFile.toUtf8());
        environment.set("PATH", (dir.filePath("bin") + ":" + QString::fromLocal8Bit(qgetenv("PATH"))).toUtf8());

        const FontFace wide = face("Test Wide", "Regular", widePath, 0, true, false);
        const FontFace narrow = face("Test Narrow", "Regular", narrowPath, 0, false, true);

        const QString fcList = dir.filePath("bin/fc-list");
        const QString fcCache = dir.filePath("bin/fc-cache");
        QVERIFY(write(fcCache, "#!/bin/sh\nexit 0\n"));
        QVERIFY(write(fcList, "#!/bin/sh\nhead -c 17000000 /dev/zero | tr '\\0' 'x'\n"));
        QFile::setPermissions(fcList, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile::setPermissions(fcCache, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        {
            Backend backend(QVector<FontFace>{wide, narrow});
            backend.setFamily("Bounded Helper Family");
            backend.mix();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
            QVERIFY2(backend.error().contains("fc-list produced too much output"),
                     qPrintable(backend.error()));
        }

        QVERIFY(write(fcList, "#!/bin/sh\nexit 0\n"));
        QVERIFY(write(fcCache, "#!/bin/sh\nhead -c 2000000 /dev/zero | tr '\\0' 'x'\n"));
        QFile::setPermissions(fcList, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile::setPermissions(fcCache, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        {
            Backend backend(QVector<FontFace>{wide, narrow});
            backend.setFamily("Bounded Cache Family");
            backend.mix();
            QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 30000);
            QVERIFY2(backend.error().contains("fc-cache produced too much output"),
                     qPrintable(backend.error()));
        }
        // The pair is rolled back when post-publication verification fails:
        // a failed install never leaves a new font or scan rule behind.
        QVERIFY(!QFileInfo::exists(dir.filePath("data/fonts/fontmix/BoundedCacheFamily-Regular.otf")));
        QVERIFY(!QFileInfo::exists(configDir + "/99-fontmix-boundedcachefamily-regular.conf"));
        for (const QString &folder : {dir.filePath("data/fonts/fontmix"), configDir}) {
            const QStringList entries = QDir(folder).entryList(QDir::Files | QDir::Hidden);
            for (const QString &name : entries) {
                QVERIFY2(!name.endsWith(".tmp"), qPrintable(folder + "/" + name));
                QVERIFY2(!name.endsWith(".bak"), qPrintable(folder + "/" + name));
                QVERIFY2(!name.endsWith(".journal"), qPrintable(folder + "/" + name));
            }
        }
    }

    void mixerRecoversPartialPublication() {
        QTemporaryDir dir;
        const QString fontsDir = dir.filePath("fonts");
        const QString configDir = dir.filePath("config");
        QVERIFY(QDir().mkpath(fontsDir));
        QVERIFY(QDir().mkpath(configDir));
        const QString family = "Recovery Test Family";
        const QString outPath = fontsDir + "/RecoveryTestFamily-Regular.otf";
        const QString configPath = configDir + "/99-fontmix-recoverytestfamily-regular.conf";
        const QString journalPath = configDir + "/.fontmix-recoverytestfamily-regular.journal";
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, sys
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
mixer.recover_transaction(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
)PY";
        auto recover = [&]() {
            QProcess python;
            python.start(pythonInterpreter(), {"-c", script, mixerScript, journalPath, family, outPath, configPath});
            if (!python.waitForStarted(5000))
                return QString("python could not start");
            if (!python.waitForFinished(30000))
                return QString("python timed out");
            if (python.exitStatus() != QProcess::NormalExit || python.exitCode() != 0)
                return QString::fromUtf8(python.readAllStandardError()).trimmed();
            return QString();
        };
        auto journalEntry = [](const QString &path, const QString &backup,
                               const QByteArray &oldContents, const QByteArray &newContents) {
            QJsonObject entry;
            entry["path"] = path;
            entry["backup"] = backup.isEmpty() ? QJsonValue() : QJsonValue(backup);
            entry["oldSha256"] = backup.isEmpty() ? QJsonValue()
                                                  : QJsonValue(QString::fromLatin1(QCryptographicHash::hash(
                                                        oldContents, QCryptographicHash::Sha256).toHex()));
            entry["newSha256"] = QString::fromLatin1(
                QCryptographicHash::hash(newContents, QCryptographicHash::Sha256).toHex());
            return entry;
        };

        // A crash after replacing only the font leaves the new font beside
        // the old rule. Recovery restores both from their backups.
        const QByteArray oldFont("old font bytes");
        const QByteArray newFont("new partial font bytes");
        const QByteArray oldRule("<fontconfig>old rule</fontconfig>");
        const QByteArray newRule("<fontconfig>new rule</fontconfig>");
        const QString fontBackup = fontsDir + "/.font.tmp-font.abcdef12.bak";
        const QString configBackup = configDir + "/.rule.abcdef12.bak";
        const QString stagedFont = fontsDir + "/.staged.abcdef12.tmp";
        const QString stagedRule = configDir + "/.staged.abcdef12.tmp";
        QVERIFY(write(fontBackup, oldFont));
        QVERIFY(write(configBackup, oldRule));
        QVERIFY(write(outPath, newFont));
        QVERIFY(write(configPath, oldRule));
        QVERIFY(write(stagedRule, newRule));
        QJsonArray staged;
        staged.append(stagedFont);
        staged.append(stagedRule);
        QJsonArray targets;
        targets.append(journalEntry(outPath, fontBackup, oldFont, newFont));
        targets.append(journalEntry(configPath, configBackup, oldRule, newRule));
        QJsonObject journal;
        journal["version"] = 1;
        journal["family"] = family;
        journal["outPath"] = outPath;
        journal["configPath"] = configPath;
        journal["staged"] = staged;
        journal["targets"] = targets;
        QVERIFY(write(journalPath, QJsonDocument(journal).toJson()));
        QString problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        auto bytes = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QCOMPARE(bytes(outPath), oldFont);
        QCOMPARE(bytes(configPath), oldRule);
        QVERIFY(!QFileInfo::exists(fontBackup));
        QVERIFY(!QFileInfo::exists(configBackup));
        QVERIFY(!QFileInfo::exists(stagedRule));
        QVERIFY(!QFileInfo::exists(journalPath));

        // A first-time publication that crashed after creating the font has
        // no backup: recovery removes the matching new file and keeps the old
        // absent state for the rule.
        QVERIFY(QFile::remove(outPath));
        QVERIFY(QFile::remove(configPath));
        QVERIFY(write(outPath, newFont));
        const QString configStaged = configDir + "/.newrule.abcdef12.tmp";
        QVERIFY(write(configStaged, newRule));
        QJsonArray stagedNew;
        stagedNew.append(configStaged);
        stagedNew.append(configDir + "/.missing.abcdef12.tmp");
        QJsonArray targetsNew;
        targetsNew.append(journalEntry(outPath, QString(), QByteArray(), newFont));
        targetsNew.append(journalEntry(configPath, QString(), QByteArray(), newRule));
        QJsonObject journalNew;
        journalNew["version"] = 1;
        journalNew["family"] = family;
        journalNew["outPath"] = outPath;
        journalNew["configPath"] = configPath;
        journalNew["staged"] = stagedNew;
        journalNew["targets"] = targetsNew;
        QVERIFY(write(journalPath, QJsonDocument(journalNew).toJson()));

        // A mismatched file is never deleted as if it were ours.
        const QByteArray stranger("someone else's file");
        QVERIFY(write(outPath, stranger));
        problem = recover();
        QVERIFY2(problem.contains("unexpected file"), qPrintable(problem));
        QCOMPARE(bytes(outPath), stranger);
        QVERIFY(QFileInfo::exists(journalPath));

        QVERIFY(QFile::remove(outPath));
        QVERIFY(write(outPath, newFont));
        problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QVERIFY(!QFileInfo::exists(outPath));
        QVERIFY(!QFileInfo::exists(configPath));
        QVERIFY(!QFileInfo::exists(configStaged));
        QVERIFY(!QFileInfo::exists(journalPath));
    }

    void mixerRecoveryVerifiesBackupAndDestination() {
        QTemporaryDir dir;
        const QString fontsDir = dir.filePath("fonts");
        const QString configDir = dir.filePath("config");
        QVERIFY(QDir().mkpath(fontsDir));
        QVERIFY(QDir().mkpath(configDir));
        const QString family = "Recovery Test Family";
        const QString outPath = fontsDir + "/RecoveryTestFamily-Regular.otf";
        const QString configPath = configDir + "/99-fontmix-recoverytestfamily-regular.conf";
        const QString journalPath = configDir + "/.fontmix-recoverytestfamily-regular.journal";
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, sys
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
mixer.recover_transaction(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
)PY";
        auto recover = [&]() {
            QProcess python;
            python.start(pythonInterpreter(), {"-c", script, mixerScript, journalPath, family, outPath, configPath});
            if (!python.waitForStarted(5000))
                return QString("python could not start");
            if (!python.waitForFinished(30000))
                return QString("python timed out");
            if (python.exitStatus() != QProcess::NormalExit || python.exitCode() != 0)
                return QString::fromUtf8(python.readAllStandardError()).trimmed();
            return QString();
        };
        auto bytes = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        auto journalEntry = [](const QString &path, const QString &backup,
                               const QByteArray &oldContents, const QByteArray &newContents) {
            QJsonObject entry;
            entry["path"] = path;
            entry["backup"] = backup.isEmpty() ? QJsonValue() : QJsonValue(backup);
            entry["oldSha256"] = backup.isEmpty() ? QJsonValue()
                                                  : QJsonValue(QString::fromLatin1(QCryptographicHash::hash(
                                                        oldContents, QCryptographicHash::Sha256).toHex()));
            entry["newSha256"] = QString::fromLatin1(
                QCryptographicHash::hash(newContents, QCryptographicHash::Sha256).toHex());
            return entry;
        };
        const QByteArray oldFont("old font bytes");
        const QByteArray newFont("new partial font bytes");
        const QByteArray oldRule("<fontconfig>old rule</fontconfig>");
        const QByteArray newRule("<fontconfig>new rule</fontconfig>");
        const QByteArray stranger("someone else's new file");
        const QString fontBackup = fontsDir + "/.font.0123456789abcdef.bak";
        const QString configBackup = configDir + "/.rule.0123456789abcdef.bak";
        const QString stagedRule = configDir + "/.staged.abcdef12.tmp";
        auto writeJournal = [&]() {
            QJsonArray staged;
            staged.append(stagedRule);
            QJsonArray targets;
            targets.append(journalEntry(outPath, fontBackup, oldFont, newFont));
            targets.append(journalEntry(configPath, configBackup, oldRule, newRule));
            QJsonObject journal;
            journal["version"] = 1;
            journal["family"] = family;
            journal["outPath"] = outPath;
            journal["configPath"] = configPath;
            journal["staged"] = staged;
            journal["targets"] = targets;
            return write(journalPath, QJsonDocument(journal).toJson());
        };

        // A tampered backup is reported and never restored over the partial
        // update; nothing is changed until the backup matches again.
        QVERIFY(write(fontBackup, oldFont));
        QVERIFY(write(configBackup, oldRule));
        QVERIFY(write(outPath, newFont));
        QVERIFY(write(configPath, oldRule));
        QVERIFY(write(stagedRule, newRule));
        QVERIFY(writeJournal());
        QVERIFY(write(fontBackup, "tampered backup"));
        QString problem = recover();
        QVERIFY2(problem.contains("does not match the recorded old file"), qPrintable(problem));
        QCOMPARE(bytes(outPath), newFont);
        QCOMPARE(bytes(configPath), oldRule);
        QCOMPARE(bytes(fontBackup), QByteArray("tampered backup"));
        QVERIFY(QFileInfo::exists(journalPath));
        QVERIFY(QFileInfo::exists(configBackup));
        QVERIFY(QFileInfo::exists(stagedRule));

        QVERIFY(write(fontBackup, oldFont));
        problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(bytes(outPath), oldFont);
        QCOMPARE(bytes(configPath), oldRule);
        QVERIFY(!QFileInfo::exists(fontBackup));
        QVERIFY(!QFileInfo::exists(configBackup));
        QVERIFY(!QFileInfo::exists(stagedRule));
        QVERIFY(!QFileInfo::exists(journalPath));

        // An externally changed destination is also detected before any file
        // is restored, so the other target is not rolled back either.
        QVERIFY(write(fontBackup, oldFont));
        QVERIFY(write(configBackup, oldRule));
        QVERIFY(write(outPath, newFont));
        QVERIFY(write(configPath, stranger));
        QVERIFY(write(stagedRule, newRule));
        QVERIFY(writeJournal());
        problem = recover();
        QVERIFY2(problem.contains("unexpected file"), qPrintable(problem));
        QCOMPARE(bytes(outPath), newFont);
        QCOMPARE(bytes(configPath), stranger);
        QCOMPARE(bytes(fontBackup), oldFont);
        QCOMPARE(bytes(configBackup), oldRule);
        QVERIFY(QFileInfo::exists(journalPath));
    }

    void mixerRecoveryVerifiesBeforeCommitting() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("bin"));
        const QString fontsDir = dir.filePath("fonts");
        const QString configDir = dir.filePath("config");
        QVERIFY(QDir().mkpath(fontsDir));
        QVERIFY(QDir().mkpath(configDir));
        const QString family = "Recovery Verify Family";
        const QString outPath = fontsDir + "/RecoveryVerifyFamily-Regular.otf";
        const QString configPath = configDir + "/99-fontmix-recoveryverifyfamily-regular.conf";
        const QString journalPath = configDir + "/.fontmix-recoveryverifyfamily-regular.journal";
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, sys
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
mixer.recover_transaction(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
)PY";
        auto recover = [&]() {
            QProcess python;
            python.start(pythonInterpreter(), {"-c", script, mixerScript, journalPath, family, outPath, configPath});
            if (!python.waitForStarted(5000))
                return QString("python could not start");
            if (!python.waitForFinished(30000))
                return QString("python timed out");
            if (python.exitStatus() != QProcess::NormalExit || python.exitCode() != 0)
                return QString::fromUtf8(python.readAllStandardError()).trimmed();
            return QString();
        };
        auto bytes = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        auto journalEntry = [](const QString &path, const QString &backup,
                               const QByteArray &oldContents, const QByteArray &newContents) {
            QJsonObject entry;
            entry["path"] = path;
            entry["backup"] = backup;
            entry["oldSha256"] = QString::fromLatin1(QCryptographicHash::hash(
                oldContents, QCryptographicHash::Sha256).toHex());
            entry["newSha256"] = QString::fromLatin1(QCryptographicHash::hash(
                newContents, QCryptographicHash::Sha256).toHex());
            return entry;
        };
        const QByteArray oldFont("old font bytes");
        const QByteArray newFont("new font bytes");
        const QByteArray oldRule("<fontconfig>old rule</fontconfig>");
        const QByteArray newRule("<fontconfig>new rule</fontconfig>");
        const QString fontBackup = fontsDir + "/.font.0123456789abcdef.bak";
        const QString configBackup = configDir + "/.rule.0123456789abcdef.bak";
        auto writeState = [&](bool verified) {
            QVERIFY(write(fontBackup, oldFont));
            QVERIFY(write(configBackup, oldRule));
            QVERIFY(write(outPath, newFont));
            QVERIFY(write(configPath, newRule));
            QJsonArray targets;
            targets.append(journalEntry(outPath, fontBackup, oldFont, newFont));
            targets.append(journalEntry(configPath, configBackup, oldRule, newRule));
            QJsonObject journal;
            journal["version"] = 1;
            journal["family"] = family;
            journal["outPath"] = outPath;
            journal["configPath"] = configPath;
            journal["staged"] = QJsonArray{};
            journal["targets"] = targets;
            journal["verified"] = verified;
            QVERIFY(write(journalPath, QJsonDocument(journal).toJson()));
        };

        // A fake fontconfig answers the recovery-time verification.
        const QString fakeDir = dir.filePath("bin");
        QVERIFY(write(fakeDir + "/fc-cache", "#!/bin/sh\nexit 0\n"));
        QFile::setPermissions(fakeDir + "/fc-cache", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString fakeFcList = fakeDir + "/fc-list";
        auto setSpacing = [&](const QString &spacing, bool fail = false) {
            const QString body = fail ? QStringLiteral("#!/bin/sh\nexit 1\n")
                : QStringLiteral("#!/bin/sh\nprintf '%1\\t%2\\n' '%3'\n").arg(outPath, spacing);
            QVERIFY(write(fakeFcList, body.toUtf8()));
            QFile::setPermissions(fakeFcList, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        TestEnvironment environment;
        environment.set("PATH", (fakeDir + ":" + QString::fromLocal8Bit(qgetenv("PATH"))).toUtf8());

        // An interrupted update is verified while its backups still exist, and
        // only then committed.
        writeState(false);
        setSpacing("100");
        QString problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(bytes(outPath), newFont);
        QCOMPARE(bytes(configPath), newRule);
        QVERIFY(!QFileInfo::exists(fontBackup));
        QVERIFY(!QFileInfo::exists(configBackup));
        QVERIFY(!QFileInfo::exists(journalPath));

        // If that verification fails, the old pair comes back from backups.
        writeState(false);
        setSpacing("90");
        problem = recover();
        QVERIFY2(problem.contains("failed verification"), qPrintable(problem));
        QCOMPARE(bytes(outPath), oldFont);
        QCOMPARE(bytes(configPath), oldRule);
        QVERIFY(!QFileInfo::exists(fontBackup));
        QVERIFY(!QFileInfo::exists(configBackup));
        QVERIFY(!QFileInfo::exists(journalPath));

        // A journal that already records verification success commits without
        // asking fontconfig again.
        writeState(true);
        setSpacing(QString(), true);
        problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(bytes(outPath), newFont);
        QCOMPARE(bytes(configPath), newRule);
        QVERIFY(!QFileInfo::exists(journalPath));

        // A changed backup is left alone even when the transaction commits.
        writeState(true);
        QVERIFY(write(fontBackup, "changed backup"));
        problem = recover();
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QCOMPARE(bytes(fontBackup), QByteArray("changed backup"));
        QVERIFY(!QFileInfo::exists(configBackup));
        QVERIFY(!QFileInfo::exists(journalPath));
    }

    void mixerPublishesJournalAtomically() {
        QTemporaryDir dir;
        const QString journalPath = dir.filePath("config/.fontmix-test.journal");
        QVERIFY(QDir().mkpath(dir.filePath("config")));
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, json, os, sys
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
path = sys.argv[2]
directory = os.path.dirname(path)
base = os.path.basename(path)
mixer.write_journal(path, {"hello": "world"})
with open(path, "rb") as handle:
    assert json.loads(handle.read().decode("utf-8")) == {"hello": "world"}
assert (os.stat(path).st_mode & 0o777) == 0o600
temps = [n for n in os.listdir(directory) if n.startswith("." + base + ".fontmix-")]
assert not temps, temps
original = open(path, "rb").read()
try:
    mixer.write_journal(path, {"other": 1})
except RuntimeError as error:
    assert "already exists" in str(error), str(error)
else:
    raise SystemExit("existing journal was overwritten")
assert open(path, "rb").read() == original
temps = [n for n in os.listdir(directory) if n.startswith("." + base + ".fontmix-")]
assert not temps, temps
os.unlink(path)
leftover = os.path.join(directory, "." + base + ".fontmix-deadbeef.tmp")
with open(leftover, "wb") as handle:
    handle.write(b'{"partial":')
mixer.cleanup_staging(path)
assert not os.path.exists(leftover)
assert not os.path.exists(path)
)PY";
        QProcess python;
        python.start(pythonInterpreter(), {"-c", script, mixerScript, journalPath});
        QVERIFY(python.waitForStarted(5000));
        QVERIFY(python.waitForFinished(30000));
        QVERIFY2(python.exitStatus() == QProcess::NormalExit && python.exitCode() == 0,
                 python.readAllStandardError().constData());
    }

    void mixerValidatesFamilyNamesAndXml() {
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, sys
from xml.dom.minidom import parseString
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
for bad in ("A,B", "A\nB", "A\x00B", "\uffff", "x" * 121):
    try:
        mixer.validate_family(bad)
    except RuntimeError:
        pass
    else:
        raise SystemExit("accepted invalid family: %r" % (bad,))
for good in ("Plain Family", "A--B & <C> " + chr(34) + "D" + chr(34), "Font Mix — 日本語"):
    mixer.validate_family(good)
    document = parseString(mixer.config_xml(good))
    text = document.documentElement.getElementsByTagName("string")[0].firstChild.data
    assert text == good, (text, good)
marker = mixer.config_marker("A--B")
assert marker.count("--") == 2, marker
assert "A- -B" in marker, marker
)PY";
        QProcess python;
        python.start(pythonInterpreter(), {"-c", script, mixerScript});
        QVERIFY(python.waitForStarted(5000));
        QVERIFY(python.waitForFinished(30000));
        QVERIFY2(python.exitStatus() == QProcess::NormalExit && python.exitCode() == 0,
                 python.readAllStandardError().constData());
    }

    void concurrentMixesCoordinatePublication() {
        QTemporaryDir dir;
        for (const char *sub : {"home", "data/fonts", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));
        const QString widePath = dir.filePath("data/fonts/wide.ttf");
        const QString narrowPath = dir.filePath("data/fonts/narrow.ttf");
        QString error;
        QVERIFY2(makeSyntheticFonts(widePath, narrowPath, &error), qPrintable(error));
        const QString configDir = dir.filePath("config/fontconfig/conf.d");
        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());
        const QString configFile = dir.filePath("fonts.conf");
        QVERIFY(write(configFile, minimalFontConfig(dir.path(), configDir)));
        environment.set("FONTCONFIG_FILE", configFile.toUtf8());

        const QString binary = QCoreApplication::applicationDirPath() + "/fontmix";
        QProcess first;
        QProcess second;
        const QStringList arguments{"mix", "--wide", "Test Wide", "--narrow", "Test Narrow",
                                    "--name", "Concurrent Mix Family", "--json"};
        first.start(binary, arguments);
        second.start(binary, arguments);
        QVERIFY(first.waitForStarted(5000));
        QVERIFY(second.waitForStarted(5000));
        QVERIFY(first.waitForFinished(120000));
        QVERIFY(second.waitForFinished(120000));
        QCOMPARE(first.exitStatus(), QProcess::NormalExit);
        QCOMPARE(second.exitStatus(), QProcess::NormalExit);
        QVERIFY2(first.exitCode() == 0, first.readAllStandardError().constData());
        QVERIFY2(second.exitCode() == 0, second.readAllStandardError().constData());
        QVERIFY(QJsonDocument::fromJson(first.readAllStandardOutput()).object().value("ok").toBool());
        QVERIFY(QJsonDocument::fromJson(second.readAllStandardOutput()).object().value("ok").toBool());

        const QString fontsDir = dir.filePath("data/fonts/fontmix");
        for (const QString &folder : {fontsDir, configDir}) {
            const QStringList entries = QDir(folder).entryList(QDir::Files | QDir::Hidden);
            for (const QString &name : entries) {
                QVERIFY2(!name.endsWith(".tmp"), qPrintable(folder + "/" + name));
                QVERIFY2(!name.endsWith(".bak"), qPrintable(folder + "/" + name));
                QVERIFY2(!name.endsWith(".journal"), qPrintable(folder + "/" + name));
            }
        }
        const QJsonObject inspected = inspectFont(fontsDir + "/ConcurrentMixFamily-Regular.otf", &error);
        QVERIFY2(!inspected.isEmpty(), qPrintable(error));
        QCOMPARE(inspected.value("families").toString(), QString("Concurrent Mix Family"));
    }

    void mixerHelperRunnerEnforcesDeadline() {
        const QString mixerScript = QStringLiteral(FONTMIX_SOURCE_DIR "/src/mixer.py");
        const char *script = R"PY(
import importlib.util, sys
spec = importlib.util.spec_from_file_location("fontmix_mixer", sys.argv[1])
mixer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mixer)
try:
    mixer.run_bounded([sys.executable, "-c", "import time; time.sleep(5)"], 1, 1024, 1024)
except RuntimeError as error:
    if "did not finish within 1 seconds" in str(error):
        sys.exit(0)
    raise
raise SystemExit("helper was not bounded")
)PY";
        QProcess python;
        python.start(pythonInterpreter(), {"-c", script, mixerScript});
        QVERIFY(python.waitForStarted(5000));
        QVERIFY(python.waitForFinished(15000));
        QVERIFY2(python.exitStatus() == QProcess::NormalExit && python.exitCode() == 0,
                 python.readAllStandardError().constData());
    }

    void mixReportsAMissingFont() {
        QTemporaryDir dir;
        for (const char *sub : {"home", "data", "config", "cache"})
            QVERIFY(QDir(dir.path()).mkpath(sub));
        TestEnvironment environment;
        environment.set("HOME", dir.filePath("home").toUtf8());
        environment.set("XDG_DATA_HOME", dir.filePath("data").toUtf8());
        environment.set("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
        environment.set("XDG_CACHE_HOME", dir.filePath("cache").toUtf8());

        const FontFace wide = face("Missing Wide", "Regular", dir.filePath("missing-wide.ttf"), 0, true, false);
        const FontFace narrow = face("Missing Narrow", "Regular", dir.filePath("missing-narrow.ttf"), 0, false, true);
        Backend backend(QVector<FontFace>{wide, narrow});
        backend.mix();
        QTRY_VERIFY_WITH_TIMEOUT(!backend.busy(), 60000);
        QVERIFY(backend.error().contains("font file not found"));
        QCOMPARE(backend.resultSpacing(), -1);
        QCOMPARE(backend.progress(), 0);
        QVERIFY(backend.canMix());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());

        const FontFace wide = face("Test Wide", "Regular", "/nonexistent/wide.ttf", 0, true, false);
        const FontFace narrow = face("Test Narrow", "Regular", "/nonexistent/narrow.ttf", 0, false, true);
        Backend backend(QVector<FontFace>{wide, narrow});

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *wideSelection = item(window->contentItem(), "wideSelection");
        auto *narrowSelection = item(window->contentItem(), "narrowSelection");
        QVERIFY(wideSelection);
        QVERIFY(narrowSelection);
        QCOMPARE(wideSelection->property("text").toString(), QString("Selected: Test Wide · Regular"));
        QCOMPARE(narrowSelection->property("text").toString(), QString("Selected: Test Narrow · Regular"));

        auto *familyField = item(window->contentItem(), "familyField");
        QVERIFY(familyField);
        QCOMPARE(familyField->property("text").toString(), QString("Test Wide + Test Narrow Mix"));

        auto *preview = item(window->contentItem(), "preview");
        QVERIFY(preview);
        QVERIFY(preview->property("text").toString().contains("press Mix"));
        auto *resultPath = item(window->contentItem(), "resultPath");
        QVERIFY(resultPath);
        QVERIFY(!resultPath->property("visible").toBool());
        auto *mixButton = item(window->contentItem(), "mixButton");
        QVERIFY(mixButton);
        QVERIFY(mixButton->property("enabled").toBool());
        QCOMPARE(mixButton->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        // ? opens the shortcut sheet and Escape closes it; F1 toggles it too.
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(!help->property("visible").toBool());

        // While a text field has the keyboard, Space types into it instead of
        // starting a mix; Escape drops focus so the bare shortcuts work again.
        auto *wideSearch = item(window->contentItem(), "wideSearch");
        QVERIFY(wideSearch);
        wideSearch->forceActiveFocus();
        QTRY_VERIFY(wideSearch->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Space);
        QCOMPARE(wideSearch->property("text").toString(), QString(" "));
        QVERIFY(!backend.busy());
        QVERIFY(backend.error().isEmpty());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!wideSearch->hasActiveFocus());

        // Filtering the list by name narrows what the picker shows.
        wideSearch->forceActiveFocus();
        for (const QChar c : QString("Wide"))
            QTest::keyClick(window, c.toLatin1());
        QTRY_COMPARE(backend.property("wideKey").toString(), wide.key());
        auto *wideList = item(window->contentItem(), "wideList");
        QVERIFY(wideList);
        QCOMPARE(wideList->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(FontMixTests)
#include "fontmix_tests.moc"
