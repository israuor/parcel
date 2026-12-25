#pragma once

#include <QFile>
#include <QFileSystemWatcher>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVariantList>
#include <functional>

#include "google.h"
#include "mail.h"
#include "store.h"

// The tracked parcels as the window shows them, and the ways they get news.
// Without Claude, on start, every hour, and on demand: new AliExpress orders
// and their tracking numbers from AliExpress's emails in Gmail, then tracking
// from Cainiao. And the refresh, the fallback: Claude Code run with Claude in
// Chrome, finding new shop orders and looking up what Cainiao doesn't know,
// writing what it finds through `parcel update`.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList parcels READ parcels NOTIFY parcelsChanged)
    Q_PROPERTY(QVariantList archived READ archived NOTIFY parcelsChanged)
    Q_PROPERTY(QString lastRefresh READ lastRefresh NOTIFY parcelsChanged)
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY refreshingChanged)
    Q_PROPERTY(bool updating READ updating NOTIFY updatingChanged)
    Q_PROPERTY(QString progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(bool mailConnected READ mailConnected NOTIFY mailChanged)
    Q_PROPERTY(bool mailConnecting READ mailConnecting NOTIFY mailChanged)

public:
    // Tests pass their own data file, a fake claude and parcel binary, and
    // folders standing in for Cainiao and the Gmail API.
    explicit Backend(const QString &dataPath = Store::defaultPath(), const QString &claude = {},
                     const QString &self = {}, const QString &trackingBase = {}, const QString &mailBase = {},
                     QObject *parent = nullptr);
    ~Backend() override;

    // The main view's parcels, and the archived ones, each in its own list.
    QVariantList parcels() const { return m_parcels; }
    QVariantList archived() const { return m_archived; }
    QString lastRefresh() const { return m_lastRefresh; }
    bool refreshing() const { return m_process.state() != QProcess::NotRunning; }
    bool updating() const { return m_pending > 0 || m_checkingMail; }
    QString progress() const { return m_progress; }
    QString error() const { return m_error; }
    bool mailConnected() const { return m_google.connected(); }
    bool mailConnecting() const { return m_google.connecting(); }
    GoogleAuth &google() { return m_google; }

    // With an order, the number replaces that order's entry (an order not
    // shipped yet, or an Amazon order without a tracking number).
    Q_INVOKABLE bool add(const QString &number, const QString &name, const QString &order = {});
    Q_INVOKABLE void remove(const QString &number);
    Q_INVOKABLE void archive(const QString &number, bool archived);
    // Reads new AliExpress emails, when Gmail is connected, then fetches
    // tracking from Cainiao for every parcel that isn't delivered.
    Q_INVOKABLE void updateTracking();
    // Signs in to Google in the browser, for read-only Gmail access.
    Q_INVOKABLE void connectMail();
    Q_INVOKABLE void disconnectMail();
    // The emails already read, kept beside the data in mail.json.
    QString mailStatePath() const;
    // Updates now, and then every hour while the app runs.
    void startHourlyUpdates();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void cancelRefresh();
    Q_INVOKABLE void openTracking(const QString &number) const;
    Q_INVOKABLE void openOrder(const QString &order) const;
    // The parcel's page: its shop's tracking page when an email gave one,
    // the order while it has no tracking number, or else the tracking page.
    Q_INVOKABLE void openParcel(const QVariantMap &parcel) const;
    Q_INVOKABLE void copy(const QString &text) const;
    // Each refresh writes what Claude did to refresh.log beside the data
    // (the one before it is kept as refresh.log.1); this opens it.
    Q_INVOKABLE void openLog() const;
    QString logPath() const;

    // What a refresh runs: the prompt, with this binary's path in it, and
    // claude's arguments, which allow only Chrome and that binary.
    QString refreshPrompt() const;
    QStringList refreshArguments() const;

signals:
    void parcelsChanged();
    void refreshingChanged();
    void updatingChanged();
    void progressChanged();
    void errorChanged();
    void mailChanged();

private:
    void reload();
    void watch();
    bool change(const std::function<bool(Store &)> &edit);
    void setError(const QString &error);
    void setProgress(const QString &progress);
    void readOutput();
    void finished(int exitCode, QProcess::ExitStatus status);
    void tracked(const QString &number, QNetworkReply *reply, bool iherb);
    bool fetchTracking();
    void mailChecked(const QSet<QString> &listed, const QList<Mail::Notice> &read, const QString &error);
    QSet<QString> seenMail() const;
    void stampChecked();
    // Item pictures, kept in images/ beside the data: each is downloaded
    // once, from the shops' own image servers only.
// Points a parcel or an item at its downloaded picture, or fetches it.
    void addPicture(QVariantMap &entry);
    QString imageFile(const QString &url) const;
    void fetchImage(const QString &url);
    void pruneImages();
    void log(const QString &line);

    QString m_dataPath;
    QString m_claude;
    QString m_self;
    QVariantList m_parcels;
    QVariantList m_archived;
    QString m_lastRefresh;
    QString m_progress;
    QString m_error;
    QByteArray m_buffer;
    QString m_result;
    bool m_cancelled = false;
    QFileSystemWatcher m_watcher;
    QProcess m_process;
    QString m_trackingBase;
    QNetworkAccessManager m_network;
    QTimer m_hourly;
    int m_pending = 0;
    int m_failed = 0;
    int m_asked = 0;
    bool m_trackingFailed = false;
    // When Cainiao may be asked again, or nothing when it may be now.
    QDateTime cainiaoPause() const;
    void setBlocked(const QDateTime &until);
    GoogleAuth m_google;
    Gmail m_gmail;
    bool m_checkingMail = false;
    bool m_mailFailed = false;
    QSet<QString> m_imagesAsked;
    QFile m_log;
};
