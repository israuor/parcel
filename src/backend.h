#pragma once

#include <QFile>
#include <QFileSystemWatcher>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVariantList>
#include <functional>

#include "store.h"

// The tracked parcels as the window shows them, and the two ways they get
// news: tracking from Cainiao, fetched directly (on start, every hour, and on
// demand), and the refresh: Claude Code run with Claude in Chrome, finding new
// shop orders and looking up what Cainiao doesn't know, writing what it finds
// through `parcel update`.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList parcels READ parcels NOTIFY parcelsChanged)
    Q_PROPERTY(QVariantList archived READ archived NOTIFY parcelsChanged)
    Q_PROPERTY(QString lastRefresh READ lastRefresh NOTIFY parcelsChanged)
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY refreshingChanged)
    Q_PROPERTY(bool updating READ updating NOTIFY updatingChanged)
    Q_PROPERTY(QString progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    // Tests pass their own data file, a fake claude and parcel binary, and a
    // folder standing in for Cainiao.
    explicit Backend(const QString &dataPath = Store::defaultPath(), const QString &claude = {},
                     const QString &self = {}, const QString &trackingBase = {}, QObject *parent = nullptr);
    ~Backend() override;

    // The main view's parcels, and the archived ones, each in its own list.
    QVariantList parcels() const { return m_parcels; }
    QVariantList archived() const { return m_archived; }
    QString lastRefresh() const { return m_lastRefresh; }
    bool refreshing() const { return m_process.state() != QProcess::NotRunning; }
    bool updating() const { return m_pending > 0; }
    QString progress() const { return m_progress; }
    QString error() const { return m_error; }

    Q_INVOKABLE bool add(const QString &number, const QString &name);
    Q_INVOKABLE void remove(const QString &number);
    Q_INVOKABLE void archive(const QString &number, bool archived);
    // Fetches tracking from Cainiao for every parcel that isn't delivered.
    Q_INVOKABLE void updateTracking();
    // Updates now, and then every hour while the app runs.
    void startHourlyUpdates();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void cancelRefresh();
    Q_INVOKABLE void openTracking(const QString &number) const;
    Q_INVOKABLE void openOrder(const QString &order) const;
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

private:
    void reload();
    void watch();
    bool change(const std::function<bool(Store &)> &edit);
    void setError(const QString &error);
    void setProgress(const QString &progress);
    void readOutput();
    void finished(int exitCode, QProcess::ExitStatus status);
    void tracked(const QString &number, QNetworkReply *reply);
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
    QFile m_log;
};
