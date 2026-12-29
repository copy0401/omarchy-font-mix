#pragma once

#include <QEventLoopLocker>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVector>

#include <memory>

#include "fontcatalog.h"

// The app's one job: list the fonts fontconfig knows, let the user pick a wide
// and a narrow one, and run the mixer to build and install the 2:1 family.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList wideFonts READ wideFonts NOTIFY fontsChanged)
    Q_PROPERTY(QVariantList narrowFonts READ narrowFonts NOTIFY fontsChanged)
    Q_PROPERTY(bool fontsReady READ fontsReady NOTIFY fontsChanged)
    Q_PROPERTY(QString catalogError READ catalogError NOTIFY catalogErrorChanged)
    Q_PROPERTY(QString wideKey READ wideKey NOTIFY selectionChanged)
    Q_PROPERTY(QString narrowKey READ narrowKey NOTIFY selectionChanged)
    Q_PROPERTY(QString wideLabel READ wideLabel NOTIFY selectionChanged)
    Q_PROPERTY(QString narrowLabel READ narrowLabel NOTIFY selectionChanged)
    Q_PROPERTY(QString family READ family WRITE setFamily NOTIFY familyChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(int progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString stage READ stage NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QString previewFamily READ previewFamily NOTIFY resultChanged)
    Q_PROPERTY(QString resultFamily READ resultFamily NOTIFY resultChanged)
    Q_PROPERTY(QString resultPath READ resultPath NOTIFY resultChanged)
    Q_PROPERTY(int resultSpacing READ resultSpacing NOTIFY resultChanged)
    Q_PROPERTY(bool canMix READ canMix NOTIFY canMixChanged)

public:
    explicit Backend(QObject *parent = nullptr);
    // Tests hand in a catalog (and fake fc-list output) instead of running
    // fontconfig against the machine's own fonts.
    explicit Backend(const QVector<FontFace> &catalog, QObject *parent = nullptr);
    ~Backend() override;

    QVariantList wideFonts() const;
    QVariantList narrowFonts() const;
    bool fontsReady() const { return m_fontsReady; }
    QString catalogError() const { return m_catalogError; }
    QString wideKey() const { return m_wideKey; }
    QString narrowKey() const { return m_narrowKey; }
    QString wideLabel() const { return m_wideLabel; }
    QString narrowLabel() const { return m_narrowLabel; }
    QString family() const { return m_family; }
    bool busy() const { return m_busy; }
    int progress() const { return m_progress; }
    QString stage() const { return m_stage; }
    QString error() const { return m_error; }
    QString previewFamily() const { return m_previewFamily; }
    QString resultFamily() const { return m_resultFamily; }
    QString resultPath() const { return m_resultPath; }
    int resultSpacing() const { return m_resultSpacing; }
    bool canMix() const;

    Q_INVOKABLE void selectWide(const QString &key);
    Q_INVOKABLE void selectNarrow(const QString &key);
    Q_INVOKABLE void mix();

    // The JSON sent to the mixer; exposed for the tests and the CLI alike.
    QByteArray payloadFor(const FontFace &wide, const FontFace &narrow, const QString &family) const;

    void setFamily(const QString &family);

signals:
    void fontsChanged();
    void catalogErrorChanged();
    void selectionChanged();
    void familyChanged();
    void busyChanged();
    void progressChanged();
    void errorChanged();
    void resultChanged();
    void canMixChanged();

private:
    void setCatalog(const QVector<FontFace> &faces);
    void setupMixer();
    const FontFace *findFace(const QVector<FontFace> &faces, const QString &key) const;
    void refreshDefaultFamily();
    void setError(const QString &error);
    void failCatalog(const QString &message);
    void readMixErrors(bool flush);
    void handleMixFinished(int exitCode, QProcess::ExitStatus status);
    void handleMixError(QProcess::ProcessError error);
    void abortMix(const QString &message);
    void finishMix(bool success);

    QVector<FontFace> m_wideFaces;
    QVector<FontFace> m_narrowFaces;
    bool m_fontsReady = false;
    QString m_catalogError;
    QString m_wideKey;
    QString m_narrowKey;
    QString m_wideLabel;
    QString m_narrowLabel;
    QString m_family;
    bool m_familyEdited = false;
    bool m_busy = false;
    int m_progress = 0;
    QString m_stage;
    QString m_error;
    QString m_previewFamily;
    int m_previewFontId = -1;
    QString m_resultFamily;
    QString m_resultPath;
    int m_resultSpacing = -1;

    QProcess m_catalogProcess;
    QTimer m_catalogTimer;
    QByteArray m_catalogOutput;
    QByteArray m_catalogErrorOutput;
    QProcess m_mixProcess;
    QTimer m_mixTimer;
    QByteArray m_mixScript;
    QByteArray m_mixOutput;
    QByteArray m_mixErrorBuffer;
    qsizetype m_mixErrorBytes = 0;
    QStringList m_mixErrorLines;
    std::unique_ptr<QEventLoopLocker> m_locker;
};
