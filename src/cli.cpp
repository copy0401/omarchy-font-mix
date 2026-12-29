#include "cli.h"

#include "fontcatalog.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTextStream>

namespace {

QTextStream &out() {
    static QTextStream stream(stdout);
    return stream;
}

QTextStream &err() {
    static QTextStream stream(stderr);
    return stream;
}

void printUsage() {
    out() << "fontmix — mix a wide (CJK) font and a narrow (Latin) font into one 2:1\n"
             "monospaced family and install it for this user with fontconfig spacing 100.\n"
             "\n"
             "Usage:\n"
             "  fontmix                              open the window\n"
             "  fontmix list [--json]                list the scalable fonts fontconfig knows\n"
             "  fontmix mix --wide <family> --narrow <family>\n"
             "              [--wide-style <style>] [--narrow-style <style>]\n"
             "              [--name <family name>] [--out <fonts dir>] [--json]\n"
             "  fontmix help | --help | --version\n";
    out().flush();
}

int fail(const QString &message) {
    err() << "fontmix: " << message << "\n";
    err().flush();
    return 1;
}

int regularRank(const QString &style) {
    const QString lower = style.toLower();
    if (lower == "regular" || lower == "roman")
        return 0;
    if (lower == "normal" || lower == "book")
        return 1;
    if (lower == "medium")
        return 2;
    return 3;
}

// The face a family names in its usual weight, or the requested style.
const FontFace *findFace(const QVector<FontFace> &faces, const QString &family, const QString &style) {
    const FontFace *best = nullptr;
    for (const FontFace &face : faces) {
        if (face.family.compare(family, Qt::CaseInsensitive) != 0)
            continue;
        if (!style.isEmpty() && face.style.compare(style, Qt::CaseInsensitive) != 0)
            continue;
        if (!best || regularRank(face.style) < regularRank(best->style))
            best = &face;
    }
    return best;
}

QJsonObject faceObject(const FontFace &face) {
    return {
        {"family", face.family}, {"style", face.style}, {"file", face.file},
        {"index", face.index},   {"cjk", face.cjk},     {"mono", face.mono},
    };
}

int commandList(const QStringList &arguments) {
    const bool json = arguments.contains("--json");
    QString error;
    const QVector<FontFace> faces = loadFontCatalog(&error);
    if (!error.isEmpty())
        return fail(error);
    if (json) {
        QJsonArray array;
        for (const FontFace &face : faces)
            array.append(faceObject(face));
        out() << QJsonDocument(array).toJson(QJsonDocument::Compact) << "\n";
    } else {
        for (const FontFace &face : faces) {
            QStringList flags;
            if (face.cjk)
                flags << "cjk";
            if (face.mono)
                flags << "mono";
            out() << face.family << "\t" << face.style << "\t" << (flags.isEmpty() ? "-" : flags.join(','))
                  << "\t" << face.file << "#" << face.index << "\n";
        }
    }
    out().flush();
    return 0;
}

int commandMix(const QStringList &arguments) {
    QString wideFamily, wideStyle, narrowFamily, narrowStyle, name, outDir;
    bool json = false;
    for (int i = 2; i < arguments.size(); ++i) {
        const QString &argument = arguments.at(i);
        auto value = [&](QString *target) {
            if (i + 1 >= arguments.size())
                return false;
            *target = arguments.at(++i);
            return true;
        };
        if (argument == "--wide") {
            if (!value(&wideFamily))
                return fail("--wide needs a font family");
        } else if (argument == "--wide-style") {
            if (!value(&wideStyle))
                return fail("--wide-style needs a style");
        } else if (argument == "--narrow") {
            if (!value(&narrowFamily))
                return fail("--narrow needs a font family");
        } else if (argument == "--narrow-style") {
            if (!value(&narrowStyle))
                return fail("--narrow-style needs a style");
        } else if (argument == "--name") {
            if (!value(&name))
                return fail("--name needs a family name");
        } else if (argument == "--out") {
            if (!value(&outDir))
                return fail("--out needs a directory");
        } else if (argument == "--json") {
            json = true;
        } else if (argument == "--help" || argument == "-h") {
            printUsage();
            return 0;
        } else {
            return fail("unknown option " + argument);
        }
    }
    if (wideFamily.isEmpty() || narrowFamily.isEmpty())
        return fail("mix needs --wide <family> and --narrow <family>");

    QString error;
    const QVector<FontFace> faces = loadFontCatalog(&error);
    if (!error.isEmpty())
        return fail(error);
    const FontFace *wide = findFace(faces, wideFamily, wideStyle);
    const FontFace *narrow = findFace(faces, narrowFamily, narrowStyle);
    if (!wide)
        return fail(QString("no font matches --wide %1%2").arg(wideFamily,
                     wideStyle.isEmpty() ? QString() : " / " + wideStyle));
    if (!narrow)
        return fail(QString("no font matches --narrow %1%2").arg(narrowFamily,
                     narrowStyle.isEmpty() ? QString() : " / " + narrowStyle));

    QFile script(":/mixer.py");
    if (!script.open(QIODevice::ReadOnly))
        return fail("the mixer script is missing from this build");

    QJsonObject root{
        {"wide", QJsonObject{{"file", wide->file}, {"index", wide->index}, {"family", wide->family}, {"style", wide->style}}},
        {"narrow", QJsonObject{{"file", narrow->file}, {"index", narrow->index}, {"family", narrow->family}, {"style", narrow->style}}},
        {"name", name},
    };
    if (!outDir.isEmpty())
        root.insert("fontsDir", outDir);

    QProcess process;
    process.start(pythonInterpreter(), {"-", QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact))});
    if (!process.waitForStarted(5000))
        return fail("could not start " + pythonInterpreter());
    process.write(script.readAll());
    process.closeWriteChannel();
    process.waitForFinished(-1);

    const QStringList errorLines = QString::fromUtf8(process.readAllStandardError()).split('\n', Qt::SkipEmptyParts);
    for (const QString &line : errorLines)
        if (!line.startsWith("PROGRESS "))
            err() << line << "\n";
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        err().flush();
        return 1;
    }
    const QByteArray output = process.readAllStandardOutput().trimmed();
    const QJsonObject result = QJsonDocument::fromJson(output).object();
    if (json) {
        out() << output << "\n";
    } else {
        out() << "Installed " << result.value("family").toString() << " -> "
              << result.value("file").toString() << " (fontconfig spacing "
              << result.value("spacing").toInt() << ")\n";
    }
    out().flush();
    return 0;
}

} // namespace

int runCli(const QStringList &arguments) {
    const QString command = arguments.size() > 1 ? arguments.at(1) : QString();
    if (command == "help" || command == "--help" || command == "-h") {
        printUsage();
        return 0;
    }
    if (command == "--version" || command == "version") {
        out() << "fontmix " << QCoreApplication::applicationVersion() << "\n";
        out().flush();
        return 0;
    }
    if (command == "list")
        return commandList(arguments);
    if (command == "mix")
        return commandMix(arguments);
    err() << "fontmix: unknown command " << command << "\n";
    printUsage();
    return 2;
}
