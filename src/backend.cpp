#include "backend.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>

namespace {

// Where a parcel sits in the list: the ones that need attention first, the
// delivered ones last.
int rank(const QString &status) {
    static const QStringList order{"problem", "pickup", "transit", "pending", "delivered"};
    const int at = order.indexOf(status);
    return at < 0 ? 3 : at;
}

// The app launcher's PATH often lacks the user's own bin folders, where
// Claude Code installs itself.
QString findClaude() {
    const QString home = QDir::homePath();
    QString found = QStandardPaths::findExecutable("claude");
    if (found.isEmpty())
        found = QStandardPaths::findExecutable(
            "claude", {home + "/.local/state/omarchy/agent-accounts/bin", home + "/.local/bin", home + "/.claude/local",
                       "/usr/local/bin", "/usr/bin"});
    return found;
}

} // namespace

Backend::Backend(const QString &dataPath, const QString &claude, const QString &self, QObject *parent)
    : QObject(parent), m_dataPath(dataPath), m_claude(claude.isEmpty() ? findClaude() : claude),
      m_self(self.isEmpty() ? QCoreApplication::applicationFilePath() : self) {
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &Backend::readOutput);
    connect(&m_process, &QProcess::finished, this, &Backend::finished);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            setError(tr("Couldn't start Claude Code (claude). Install it and sign in, then refresh again."));
            emit refreshingChanged();
        }
    });
    connect(&m_process, &QProcess::stateChanged, this, &Backend::refreshingChanged);

    // A refresh writes the file from another process, and saves replace it,
    // so watch the folder as well as the file and re-arm after each change.
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &Backend::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Backend::reload);
    reload();
}

Backend::~Backend() {
    // The refresh belongs to the window: closing it stops Claude too.
    if (m_process.state() != QProcess::NotRunning) {
        m_process.terminate();
        if (!m_process.waitForFinished(2000))
            m_process.kill();
    }
}

void Backend::watch() {
    const QString folder = QFileInfo(m_dataPath).absolutePath();
    QDir().mkpath(folder);
    if (!m_watcher.directories().contains(folder))
        m_watcher.addPath(folder);
    if (QFile::exists(m_dataPath) && !m_watcher.files().contains(m_dataPath))
        m_watcher.addPath(m_dataPath);
}

void Backend::reload() {
    watch();
    Store store(m_dataPath);
    QString error;
    if (!store.load(&error)) {
        setError(error);
        return;
    }

    QList<QVariantMap> list;
    for (const auto &value : store.parcels())
        list << value.toObject().toVariantMap();
    std::stable_sort(list.begin(), list.end(), [](const QVariantMap &a, const QVariantMap &b) {
        const int ra = rank(a.value("status").toString()), rb = rank(b.value("status").toString());
        if (ra != rb)
            return ra < rb;
        return a.value("added").toString() > b.value("added").toString();
    });
    QVariantList parcels, archived;
    for (const auto &map : list)
        (map.value("archived").toBool() ? archived : parcels) << map;

    if (parcels == m_parcels && archived == m_archived && store.lastRefresh() == m_lastRefresh)
        return;
    m_parcels = parcels;
    m_archived = archived;
    m_lastRefresh = store.lastRefresh();
    emit parcelsChanged();
}

bool Backend::change(const std::function<bool(Store &)> &edit) {
    Store store(m_dataPath);
    QString error;
    if (!store.load(&error) || !edit(store) || !store.save(&error)) {
        if (!error.isEmpty())
            setError(error);
        return false;
    }
    reload();
    return true;
}

bool Backend::add(const QString &number, const QString &name, const QString &source) {
    if (Store::normalized(number).isEmpty())
        return false;
    setError({});
    // Adding a number again brings it back from the archive.
    return change([&](Store &store) { store.forget(number); return store.add(number, name, source.isEmpty() ? "manual" : source, {}) && store.setArchived(number, false); });
}

void Backend::remove(const QString &number) {
    change([&](Store &store) { return store.remove(number); });
}

void Backend::archive(const QString &number, bool archived) {
    change([&](Store &store) { return store.setArchived(number, archived); });
}

QString Backend::refreshPrompt() const {
    QFile file(":/refresh-prompt.md");
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll()).replace("{{PARCEL}}", m_self);
}

QStringList Backend::refreshArguments() const {
    return {"-p", refreshPrompt(),
            "--chrome",
            "--no-session-persistence",
            "--output-format", "stream-json", "--verbose",
            // Nothing runs unasked: Claude may use the browser and this
            // app's own command, and every other tool is refused.
            "--permission-mode", "dontAsk",
            "--allowedTools", "mcp__claude-in-chrome", "Bash(" + m_self + " *)"};
}

void Backend::refresh() {
    if (refreshing())
        return;
    if (m_claude.isEmpty()) {
        setError(tr("Couldn't find Claude Code (claude). Install it and sign in, then refresh again."));
        return;
    }
    setError({});
    setProgress(tr("Starting Claude in Chrome…"));
    m_buffer.clear();
    m_result.clear();
    m_cancelled = false;
    // A folder of its own, so no project's instructions come along.
    const QString folder = QFileInfo(m_dataPath).absolutePath();
    QDir().mkpath(folder);
    m_process.setWorkingDirectory(folder);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("PARCEL_DATA", m_dataPath);
    m_process.setProcessEnvironment(env);
    m_process.start(m_claude, refreshArguments());
}

void Backend::cancelRefresh() {
    if (!refreshing())
        return;
    m_cancelled = true;
    m_process.terminate();
}

void Backend::readOutput() {
    m_buffer += m_process.readAllStandardOutput();
    qsizetype end;
    while ((end = m_buffer.indexOf('\n')) >= 0) {
        const QJsonObject event = QJsonDocument::fromJson(m_buffer.left(end)).object();
        m_buffer.remove(0, end + 1);
        const QString type = event.value("type").toString();
        if (type == "result") {
            m_result = event.value("result").toString().trimmed();
            continue;
        }
        if (type != "assistant")
            continue;
        // Show what Claude is doing: the page it opens, or what it says.
        for (const auto &value : event.value("message").toObject().value("content").toArray()) {
            const QJsonObject part = value.toObject();
            if (part.value("type") == "tool_use") {
                const QString url = part.value("input").toObject().value("url").toString();
                if (!url.isEmpty())
                    setProgress(tr("Reading %1…").arg(QUrl(url).host()));
            } else if (part.value("type") == "text") {
                const QString text = part.value("text").toString().trimmed().section('\n', 0, 0);
                if (!text.isEmpty())
                    setProgress(text);
            }
        }
    }
}

void Backend::finished(int exitCode, QProcess::ExitStatus status) {
    if (m_cancelled) {
        setProgress(tr("Refresh stopped."));
    } else if (status != QProcess::NormalExit || exitCode != 0) {
        const QString detail = m_result.isEmpty()
                                   ? QString::fromUtf8(m_process.readAllStandardError()).trimmed().section('\n', -1)
                                   : m_result;
        setProgress({});
        setError(tr("The refresh failed: %1").arg(detail.isEmpty() ? tr("claude exited with %1").arg(exitCode) : detail));
    } else {
        setProgress(m_result);
        change([](Store &store) {
            store.setLastRefresh(QDateTime::currentDateTime().toString(Qt::ISODate));
            return true;
        });
    }
    emit refreshingChanged();
}

void Backend::openTracking(const QString &number) const {
    QDesktopServices::openUrl(QUrl("https://parcelsapp.com/en/tracking/" + QUrl::toPercentEncoding(number)));
}

void Backend::copy(const QString &text) const {
    if (auto *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
}

void Backend::setError(const QString &error) {
    if (error == m_error)
        return;
    m_error = error;
    emit errorChanged();
}

void Backend::setProgress(const QString &progress) {
    if (progress == m_progress)
        return;
    m_progress = progress;
    emit progressChanged();
}
