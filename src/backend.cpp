#include "backend.h"

#include "processlimits.h"

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <utility>

namespace {

QVariantMap fontEntry(const FontFace &face) {
    return {
        {"key", face.key()},
        {"family", face.family},
        {"style", face.style},
        {"label", face.label()},
        {"cjk", face.cjk},
        {"mono", face.mono},
    };
}

} // namespace

Backend::Backend(QObject *parent) : QObject(parent) {
    setupMixer();

    // fc-list runs asynchronously; the window comes up straight away and the
    // lists fill in when fontconfig answers. Its output and runtime are capped
    // so a misbehaving helper cannot exhaust memory or hang the window.
    m_catalogTimer.setSingleShot(true);
    connect(&m_catalogTimer, &QTimer::timeout, this, [this] {
        if (!m_fontsReady)
            failCatalog(QString("fc-list did not finish within %1 seconds")
                            .arg(ProcessLimits::catalogTimeoutMs / 1000));
    });
    connect(&m_catalogProcess, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray chunk = m_catalogProcess.readAllStandardOutput();
        if (m_fontsReady)
            return;
        if (m_catalogOutput.size() + chunk.size() > ProcessLimits::catalogOutput) {
            failCatalog("fc-list produced too much output");
            return;
        }
        m_catalogOutput += chunk;
    });
    connect(&m_catalogProcess, &QProcess::readyReadStandardError, this, [this] {
        const QByteArray chunk = m_catalogProcess.readAllStandardError();
        if (m_catalogErrorOutput.size() < ProcessLimits::catalogError)
            m_catalogErrorOutput += chunk.left(ProcessLimits::catalogError - m_catalogErrorOutput.size());
    });
    connect(&m_catalogProcess, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        m_catalogTimer.stop();
        const QByteArray rest = m_catalogProcess.readAllStandardOutput();
        const QByteArray restError = m_catalogProcess.readAllStandardError();
        if (m_fontsReady)
            return;
        if (m_catalogOutput.size() + rest.size() > ProcessLimits::catalogOutput) {
            failCatalog("fc-list produced too much output");
            return;
        }
        m_catalogOutput += rest;
        if (m_catalogErrorOutput.size() < ProcessLimits::catalogError)
            m_catalogErrorOutput += restError.left(ProcessLimits::catalogError - m_catalogErrorOutput.size());
        if (status == QProcess::NormalExit && exitCode == 0) {
            setCatalog(parseFontList(QString::fromUtf8(m_catalogOutput)));
        } else {
            m_catalogError = QString::fromUtf8(m_catalogErrorOutput).trimmed();
            if (m_catalogError.isEmpty())
                m_catalogError = QString("fc-list exited with status %1").arg(exitCode);
            emit catalogErrorChanged();
            m_fontsReady = true;
            emit fontsChanged();
        }
    });
    connect(&m_catalogProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || m_fontsReady)
            return;
        m_catalogTimer.stop();
        m_catalogError = "fc-list could not be started (is fontconfig installed?)";
        emit catalogErrorChanged();
        m_fontsReady = true;
        emit fontsChanged();
    });
    m_catalogTimer.start(ProcessLimits::catalogTimeoutMs);
    m_catalogProcess.start("fc-list", {"--format", fcListFormat()});
}

Backend::Backend(const QVector<FontFace> &catalog, QObject *parent) : QObject(parent) {
    setupMixer();
    setCatalog(catalog);
}

Backend::~Backend() {
    m_mixTimer.stop();
    m_catalogTimer.stop();
    if (m_previewFontId != -1)
        QFontDatabase::removeApplicationFont(m_previewFontId);
    if (m_mixProcess.state() != QProcess::NotRunning) {
        m_mixProcess.disconnect(this);
        m_mixProcess.kill();
        m_mixProcess.waitForFinished(2000);
    }
    if (m_catalogProcess.state() != QProcess::NotRunning) {
        m_catalogProcess.disconnect(this);
        m_catalogProcess.kill();
        m_catalogProcess.waitForFinished(1000);
    }
}

void Backend::failCatalog(const QString &message) {
    if (m_fontsReady)
        return;
    m_catalogTimer.stop();
    m_catalogError = message;
    // Set before killing, so the finished handler sees the error is already
    // published and does not report a second result.
    m_fontsReady = true;
    if (m_catalogProcess.state() != QProcess::NotRunning) {
        m_catalogProcess.kill();
        m_catalogProcess.waitForFinished(1000);
    }
    emit catalogErrorChanged();
    emit fontsChanged();
}

void Backend::setupMixer() {
    m_mixTimer.setSingleShot(true);
    connect(&m_mixTimer, &QTimer::timeout, this, [this] {
        if (m_busy)
            abortMix(QString("The mixer did not finish within %1 minutes")
                         .arg(ProcessLimits::mixerTimeoutMs / 60000));
    });
    connect(&m_mixProcess, &QProcess::started, this, [this] {
        // The script arrives on stdin, so no file is dropped on disk for it.
        m_mixProcess.write(m_mixScript);
        m_mixProcess.closeWriteChannel();
    });
    connect(&m_mixProcess, &QProcess::readyReadStandardOutput, this, [this] {
        const QByteArray chunk = m_mixProcess.readAllStandardOutput();
        if (!m_busy)
            return;
        if (m_mixOutput.size() + chunk.size() > ProcessLimits::mixerOutput) {
            abortMix("The mixer produced too much output.");
            return;
        }
        m_mixOutput += chunk;
    });
    connect(&m_mixProcess, &QProcess::readyReadStandardError, this, [this] {
        if (m_busy)
            readMixErrors(false);
        else
            m_mixProcess.readAllStandardError();
    });
    connect(&m_mixProcess, &QProcess::finished, this, &Backend::handleMixFinished);
    connect(&m_mixProcess, &QProcess::errorOccurred, this, &Backend::handleMixError);
}

QVariantList Backend::wideFonts() const {
    QVariantList list;
    for (const FontFace &face : m_wideFaces)
        list << fontEntry(face);
    return list;
}

QVariantList Backend::narrowFonts() const {
    QVariantList list;
    for (const FontFace &face : m_narrowFaces)
        list << fontEntry(face);
    return list;
}

bool Backend::canMix() const {
    return m_fontsReady && !m_wideKey.isEmpty() && !m_narrowKey.isEmpty() && !m_busy;
}

const FontFace *Backend::findFace(const QVector<FontFace> &faces, const QString &key) const {
    if (key.isEmpty())
        return nullptr;
    for (const FontFace &face : faces)
        if (face.key() == key)
            return &face;
    return nullptr;
}

void Backend::setCatalog(const QVector<FontFace> &faces) {
    m_wideFaces = orderedForWide(faces);
    m_narrowFaces = orderedForNarrow(faces);
    m_fontsReady = true;
    m_wideKey = m_wideFaces.isEmpty() ? QString() : m_wideFaces.first().key();
    m_narrowKey = m_narrowFaces.isEmpty() ? QString() : m_narrowFaces.first().key();
    m_wideLabel = m_wideFaces.isEmpty() ? QString() : m_wideFaces.first().label();
    m_narrowLabel = m_narrowFaces.isEmpty() ? QString() : m_narrowFaces.first().label();
    emit fontsChanged();
    refreshDefaultFamily();
    emit selectionChanged();
    emit canMixChanged();
}

void Backend::selectWide(const QString &key) {
    if (key == m_wideKey)
        return;
    const FontFace *face = findFace(m_wideFaces, key);
    if (!face)
        return;
    m_wideKey = face->key();
    m_wideLabel = face->label();
    refreshDefaultFamily();
    emit selectionChanged();
    emit canMixChanged();
}

void Backend::selectNarrow(const QString &key) {
    if (key == m_narrowKey)
        return;
    const FontFace *face = findFace(m_narrowFaces, key);
    if (!face)
        return;
    m_narrowKey = face->key();
    m_narrowLabel = face->label();
    refreshDefaultFamily();
    emit selectionChanged();
    emit canMixChanged();
}

void Backend::setFamily(const QString &family) {
    m_familyEdited = true;
    if (m_family == family)
        return;
    m_family = family;
    emit familyChanged();
}

void Backend::refreshDefaultFamily() {
    if (m_familyEdited)
        return;
    const FontFace *wide = findFace(m_wideFaces, m_wideKey);
    const FontFace *narrow = findFace(m_narrowFaces, m_narrowKey);
    if (!wide || !narrow)
        return;
    const QString suggestion = suggestedFamily(*wide, *narrow);
    if (suggestion != m_family) {
        m_family = suggestion;
        emit familyChanged();
    }
}

void Backend::setError(const QString &error) {
    if (m_error == error)
        return;
    m_error = error;
    emit errorChanged();
}

QByteArray Backend::payloadFor(const FontFace &wide, const FontFace &narrow, const QString &family) const {
    auto faceObject = [](const FontFace &face) {
        return QJsonObject{
            {"file", face.file},
            {"index", face.index},
            {"family", face.family},
            {"style", face.style},
        };
    };
    const QJsonObject root{
        {"wide", faceObject(wide)},
        {"narrow", faceObject(narrow)},
        {"name", family.trimmed()},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

void Backend::mix() {
    if (m_busy)
        return;
    const FontFace *wide = findFace(m_wideFaces, m_wideKey);
    const FontFace *narrow = findFace(m_narrowFaces, m_narrowKey);
    if (!wide || !narrow) {
        setError("Choose a wide font and a narrow font first.");
        return;
    }
    const QString family = m_family.trimmed();
    if (family.isEmpty()) {
        setError("Enter a family name first.");
        return;
    }
    if (m_mixScript.isEmpty()) {
        QFile script(":/mixer.py");
        if (!script.open(QIODevice::ReadOnly)) {
            setError("The mixer script is missing from this build.");
            return;
        }
        m_mixScript = script.readAll();
    }

    setError({});
    m_mixOutput.clear();
    m_mixErrorBuffer.clear();
    m_mixErrorBytes = 0;
    m_mixErrorLines.clear();
    m_progress = 0;
    m_stage = "drawing";
    m_previewFamily.clear();
    if (m_previewFontId != -1) {
        QFontDatabase::removeApplicationFont(m_previewFontId);
        m_previewFontId = -1;
    }
    m_resultFamily.clear();
    m_resultPath.clear();
    m_resultSpacing = -1;
    m_busy = true;
    emit progressChanged();
    emit resultChanged();
    emit busyChanged();
    emit canMixChanged();

    // The app stays up, windowless, until the font has finished installing.
    m_locker = std::make_unique<QEventLoopLocker>();
    m_mixTimer.start(ProcessLimits::mixerTimeoutMs);
    m_mixProcess.start(pythonInterpreter(), {"-", QString::fromUtf8(payloadFor(*wide, *narrow, family))});
}

void Backend::readMixErrors(bool flush) {
    if (!m_busy) {
        m_mixProcess.readAllStandardError();
        return;
    }
    const QByteArray chunk = m_mixProcess.readAllStandardError();
    if (m_mixErrorBytes + chunk.size() > ProcessLimits::mixerError) {
        abortMix("The mixer produced too much error output.");
        return;
    }
    m_mixErrorBytes += chunk.size();
    m_mixErrorBuffer += chunk;
    auto handleLine = [this](const QByteArray &raw) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty())
            return;
        if (line.startsWith("PROGRESS ")) {
            const QStringList parts = line.split(' ', Qt::SkipEmptyParts);
            if (parts.size() >= 3) {
                m_progress = parts.at(1).toInt();
                m_stage = parts.at(2);
                emit progressChanged();
            }
        } else {
            m_mixErrorLines << line;
        }
    };
    int newline = -1;
    while ((newline = m_mixErrorBuffer.indexOf('\n')) >= 0) {
        handleLine(m_mixErrorBuffer.left(newline));
        m_mixErrorBuffer.remove(0, newline + 1);
    }
    if (flush && !m_mixErrorBuffer.isEmpty()) {
        handleLine(m_mixErrorBuffer);
        m_mixErrorBuffer.clear();
    }
}

void Backend::handleMixError(QProcess::ProcessError error) {
    if (error != QProcess::FailedToStart || !m_busy)
        return;
    setError(QString("Could not start %1.").arg(m_mixProcess.program()));
    // FailedToStart means finished() will not arrive.
    finishMix(false);
}

void Backend::abortMix(const QString &message) {
    if (!m_busy)
        return;
    setError(message);
    // Clear busy before killing, so finished()/errorOccurred() cannot publish
    // a second result while the process shuts down.
    m_busy = false;
    if (m_mixProcess.state() != QProcess::NotRunning) {
        m_mixProcess.kill();
        m_mixProcess.waitForFinished(1000);
    }
    finishMix(false);
}

void Backend::handleMixFinished(int exitCode, QProcess::ExitStatus status) {
    if (!m_busy)
        return;
    m_mixTimer.stop();
    const QByteArray rest = m_mixProcess.readAllStandardOutput();
    if (m_mixOutput.size() + rest.size() > ProcessLimits::mixerOutput) {
        setError("The mixer produced too much output.");
        finishMix(false);
        return;
    }
    m_mixOutput += rest;
    readMixErrors(true);
    if (!m_busy)
        return;

    bool success = false;
    if (status == QProcess::NormalExit && exitCode == 0) {
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(m_mixOutput.trimmed(), &parseError);
        const QJsonObject object = document.object();
        const QString family = object.value("family").toString();
        const QString file = object.value("file").toString();
        const int spacing = object.value("spacing").toInt(-1);
        if (parseError.error == QJsonParseError::NoError && document.isObject()
            && object.value("ok").toBool() && !family.isEmpty() && !file.isEmpty()) {
            m_resultFamily = family;
            m_resultPath = file;
            m_resultSpacing = spacing;
            m_progress = 100;

            // Register the new font with Qt right away so the preview shows
            // the mixed face without waiting for a restart.
            m_previewFamily = family;
            m_previewFontId = QFontDatabase::addApplicationFont(file);
            if (m_previewFontId != -1) {
                const QStringList families = QFontDatabase::applicationFontFamilies(m_previewFontId);
                if (!families.isEmpty())
                    m_previewFamily = families.first();
            }
            emit resultChanged();
            success = spacing == 100;
            if (!success)
                setError(QString("fontconfig reported spacing %1 instead of 100.").arg(spacing));
        } else {
            setError("The mixer returned an unexpected result.");
        }
    } else {
        QString message;
        for (const QString &line : std::as_const(m_mixErrorLines))
            if (line.startsWith("ERROR: "))
                message = line.mid(7);
        if (message.isEmpty() && !m_mixErrorLines.isEmpty())
            message = m_mixErrorLines.last();
        if (message.isEmpty())
            message = status == QProcess::CrashExit ? "The mixer crashed."
                                                    : QString("The mixer exited with status %1.").arg(exitCode);
        setError(message);
    }
    finishMix(success);
}

void Backend::finishMix(bool success) {
    m_mixTimer.stop();
    m_busy = false;
    m_locker.reset();
    if (success) {
        m_progress = 100;
        m_stage = "done";
    } else {
        m_progress = 0;
        m_stage.clear();
    }
    emit progressChanged();
    emit busyChanged();
    emit canMixChanged();
}
