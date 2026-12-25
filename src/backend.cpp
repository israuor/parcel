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
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QCryptographicHash>
#include <QImage>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>

#include "cainiao.h"
#include "iherb.h"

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

Backend::Backend(const QString &dataPath, const QString &claude, const QString &self, const QString &trackingBase,
                 const QString &mailBase, QObject *parent)
    : QObject(parent), m_dataPath(dataPath), m_claude(claude.isEmpty() ? findClaude() : claude),
      m_self(self.isEmpty() ? QCoreApplication::applicationFilePath() : self), m_trackingBase(trackingBase),
      m_gmail(&m_google, mailBase) {
    connect(&m_google, &GoogleAuth::connectedChanged, this, &Backend::mailChanged);
    connect(&m_google, &GoogleAuth::connectingChanged, this, [this] {
        if (!m_google.connecting() && !refreshing() && !updating())
            setProgress({});
        emit mailChanged();
    });
    connect(&m_google, &GoogleAuth::failed, this, &Backend::setError);
    connect(&m_gmail, &Gmail::checked, this, &Backend::mailChecked);
    m_hourly.setInterval(60 * 60 * 1000);
    connect(&m_hourly, &QTimer::timeout, this, &Backend::updateTracking);
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &Backend::readOutput);
    connect(&m_process, &QProcess::readyReadStandardError, this, [this] {
        for (const QString &line : QString::fromUtf8(m_process.readAllStandardError()).split('\n', Qt::SkipEmptyParts))
            log("stderr: " + line);
    });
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
    // Pictures of parcels removed since the last start.
    pruneImages();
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
    for (const auto &value : store.parcels()) {
        QVariantMap map = value.toObject().toVariantMap();
        addPicture(map);
        // Several orders in one package: each item has its own.
        QVariantList items = map.value("items").toList();
        for (QVariant &value : items) {
            QVariantMap item = value.toMap();
            addPicture(item);
            value = item;
        }
        if (!items.isEmpty())
            map.insert("items", items);
        list << map;
    }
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

void Backend::addPicture(QVariantMap &entry) {
    const QString image = entry.value("image").toString();
    if (image.isEmpty())
        return;
    const QString file = imageFile(image);
    if (QFile::exists(file))
        entry.insert("imageFile", QUrl::fromLocalFile(file).toString());
    else
        fetchImage(image);
}

QString Backend::imageFile(const QString &url) const {
    const QByteArray hash = QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QFileInfo(m_dataPath).absolutePath() + "/images/" + QString::fromLatin1(hash) + ".img";
}

void Backend::fetchImage(const QString &url) {
    if (m_imagesAsked.contains(url))
        return;
    m_imagesAsked << url;
    const QUrl address(url);
    // Only the shops' image servers, never anything else an email links to
    // (tests use local files).
    static const QStringList servers{"aliexpress-media.com", "alicdn.com", "media-amazon.com", "images-iherb.com"};
    const bool allowed = address.isLocalFile()
                         || (address.scheme() == "https"
                             && std::any_of(servers.begin(), servers.end(), [&](const QString &server) {
                                    return address.host() == server || address.host().endsWith("." + server);
                                }));
    if (!allowed)
        return;
    QNetworkRequest request(address);
    request.setHeader(QNetworkRequest::UserAgentHeader, "Mozilla/5.0 (X11; Linux x86_64)");
    request.setRawHeader("Accept", "image/jpeg,image/png");
    request.setTransferTimeout(20000);
    QNetworkReply *reply = m_network.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
        reply->deleteLater();
        const QByteArray data = reply->read(5 * 1024 * 1024);
        // Kept only if it is a picture Qt can show.
        if (reply->error() != QNetworkReply::NoError || QImage::fromData(data).isNull())
            return;
        const QString file = imageFile(url);
        QDir().mkpath(QFileInfo(file).absolutePath());
        QSaveFile out(file);
        if (out.open(QIODevice::WriteOnly) && out.write(data) == data.size() && out.commit())
            reload();
    });
}

void Backend::pruneImages() {
    Store store(m_dataPath);
    if (!store.load())
        return;
    QSet<QString> used;
    auto keep = [&](const QJsonObject &entry) {
        if (const QString image = entry.value("image").toString(); !image.isEmpty())
            used << QFileInfo(imageFile(image)).fileName();
    };
    for (const auto &value : store.parcels()) {
        keep(value.toObject());
        for (const auto &item : value.toObject().value("items").toArray())
            keep(item.toObject());
    }
    QDir folder(QFileInfo(m_dataPath).absolutePath() + "/images");
    for (const QString &name : folder.entryList({"*.img"}, QDir::Files))
        if (!used.contains(name))
            folder.remove(name);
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

bool Backend::add(const QString &number, const QString &name, const QString &order) {
    if (Store::normalized(number).isEmpty())
        return false;
    setError({});
    // Adding a number again brings it back from the archive.
    return change([&](Store &store) { store.forget(number); return store.add(number, name, "manual", order) && store.setArchived(number, false); });
}

void Backend::remove(const QString &number) {
    change([&](Store &store) { return store.remove(number); });
}

void Backend::archive(const QString &number, bool archived) {
    change([&](Store &store) { return store.setArchived(number, archived); });
}

void Backend::startHourlyUpdates() {
    updateTracking();
    m_hourly.start();
}

void Backend::connectMail() {
    if (m_google.connecting())
        return;
    setError({});
    setProgress(tr("Sign in to Google in the browser…"));
    // Once connected, read the emails at once.
    auto *once = new QObject(this);
    connect(&m_google, &GoogleAuth::connectedChanged, once, [this, once] {
        delete once;
        if (m_google.connected())
            updateTracking();
    });
    connect(&m_google, &GoogleAuth::connectingChanged, once, [this, once] {
        if (!m_google.connecting() && !m_google.connected())
            delete once;
    });
    m_google.connectAccount();
}

void Backend::disconnectMail() {
    m_google.disconnectAccount();
    QFile::remove(mailStatePath());
}

QString Backend::mailStatePath() const {
    return QFileInfo(m_dataPath).absolutePath() + "/mail.json";
}

QSet<QString> Backend::seenMail() const {
    QFile file(mailStatePath());
    QSet<QString> seen;
    if (!file.open(QIODevice::ReadOnly))
        return seen;
    const QJsonObject state = QJsonDocument::fromJson(file.readAll()).object();
    // Emails read by an older Parcel are read once more, for what it now
    // takes from them (item pictures, AliExpress "order shipped", all the orders in a
    // package); applying
    // an email twice changes nothing else.
    if (state.value("version").toInt() < 4)
        return seen;
    for (const auto &id : state.value("seen").toArray())
        seen << id.toString();
    return seen;
}

void Backend::updateTracking() {
    if (updating())
        return;
    if (m_google.connected()) {
        m_checkingMail = true;
        emit updatingChanged();
        if (!refreshing())
            setProgress(tr("Reading shop emails…"));
        m_gmail.check(seenMail());
        return;
    }
    fetchTracking();
}

void Backend::mailChecked(const QSet<QString> &listed, const QList<Mail::Notice> &read, const QString &error) {
    m_checkingMail = false;
    if (!error.isEmpty()) {
        m_mailFailed = true;
        setError(tr("Couldn't read Gmail: %1").arg(error));
    } else {
        if (m_mailFailed)
            setError({});
        m_mailFailed = false;
        change([&](Store &store) {
            Mail::apply(store, read, QDateTime::currentDateTime());
            return true;
        });
        // Only the ids the search still finds: the list never grows past it.
        QJsonArray ids;
        for (const QString &id : listed)
            ids.append(id);
        QSaveFile file(mailStatePath());
        if (file.open(QIODevice::WriteOnly)) {
            file.write(QJsonDocument(QJsonObject{{"version", 4}, {"seen", ids}}).toJson(QJsonDocument::Compact));
            file.commit();
        }
    }
    if (fetchTracking())
        return;
    if (error.isEmpty())
        stampChecked();
    if (!refreshing())
        setProgress({});
    emit updatingChanged();
}

void Backend::stampChecked() {
    change([](Store &store) {
        store.setLastRefresh(QDateTime::currentDateTime().toString(Qt::ISODate));
        return true;
    });
}

// Asking on while Cainiao wants a CAPTCHA only keeps it wanting one.
static constexpr int cainiaoPauseHours = 6;

QDateTime Backend::cainiaoPause() const {
    Store store(m_dataPath);
    if (!store.load())
        return {};
    const QDateTime until = QDateTime::fromString(store.cainiaoPause(), Qt::ISODate);
    const QDateTime now = QDateTime::currentDateTime();
    // Further off than a pause lasts: the clock was wrong when it was set.
    return until > now && until <= now.addSecs(cainiaoPauseHours * 3600) ? until : QDateTime();
}

void Backend::setBlocked(const QDateTime &until) {
    m_trackingFailed = true;
    setError(tr("Cainiao wants a CAPTCHA solved, so Parcel can't get tracking from it for now. It will wait and try again after %1.").arg(until.toString("HH:mm")));
}

bool Backend::fetchTracking() {
    // Each number, and iHerb's tracking page for an iHerb parcel: iHerb
    // knows its carriers, Cainiao the rest.
    QList<QPair<QString, QUrl>> numbers;
    const QDateTime pause = cainiaoPause();
    bool waiting = false;
    for (const auto &value : m_parcels) {
        const QVariantMap parcel = value.toMap();
        // An order without a tracking number has nothing to ask about.
        if (parcel.value("status").toString() != "delivered" && !parcel.value("unshipped").toBool()
            && !parcel.value("untracked").toBool()) {
            const QString link = parcel.value("link").toString();
            const bool iherb = link.contains("iherb.com/tr/carrierTracking");
            if (!iherb && pause.isValid())
                waiting = true;
            else
                numbers << qMakePair(parcel.value("number").toString(), iherb ? QUrl(link) : QUrl());
        }
    }
    if (numbers.isEmpty()) {
        if (!waiting)
            return false;
        setBlocked(pause);
        if (!refreshing())
            setProgress({});
        emit updatingChanged();
        return true;
    }

    m_asked = numbers.size();
    m_failed = 0;
    m_pending = numbers.size();
    emit updatingChanged();
    if (!refreshing())
        setProgress(tr("Updating tracking…"));
    for (const auto &[number, iherb] : numbers) {
        QNetworkRequest request(iherb.isEmpty() ? Cainiao::url(number, m_trackingBase) : IHerb::url(iherb, m_trackingBase));
        // Both pages are made for browsers, and answer them.
        request.setHeader(QNetworkRequest::UserAgentHeader, "Mozilla/5.0 (X11; Linux x86_64)");
        request.setTransferTimeout(20000);
        QNetworkReply *reply = m_network.get(request);
        const bool fromIHerb = !iherb.isEmpty();
        connect(reply, &QNetworkReply::finished, this, [this, number, reply, fromIHerb] { tracked(number, reply, fromIHerb); });
    }
    return true;
}

void Backend::tracked(const QString &number, QNetworkReply *reply, bool iherb) {
    reply->deleteLater();
    const QByteArray body = reply->readAll();
    Cainiao::Result result = body.isEmpty() ? Cainiao::Result{} : iherb ? IHerb::parse(body) : Cainiao::parse(body);
    if (reply->error() != QNetworkReply::NoError)
        result.valid = false;
    if (result.blocked) {
        change([](Store &store) {
            store.setCainiaoPause(QDateTime::currentDateTime().addSecs(cainiaoPauseHours * 3600).toString(Qt::ISODate));
            return true;
        });
    }
    if (!result.valid) {
        ++m_failed;
    } else if (result.found) {
        change([&](Store &store) {
            const int at = store.indexOf(number);
            if (at < 0)
                return false;
            QJsonObject fields = result.fields;
            if (store.parcels()[at].toObject().value("carrier").toString().isEmpty())
                fields.insert("carrier", iherb ? "iHerb" : "Cainiao");
            // The package has a new number: one entry, under that number.
            if (!result.latest.isEmpty())
                store.renumber(number, result.latest);
            // A renumbered package's new number knows only its own part of
            // the journey: the events from before it stay.
            const QJsonObject parcel = store.parcels()[store.indexOf(number)].toObject();
            if (!parcel.value("formerNumbers").toArray().isEmpty() && fields.contains("events")) {
                QJsonArray events = fields.value("events").toArray();
                const QString oldest = events.isEmpty() ? QString() : events.last().toObject().value("time").toString();
                for (const auto &event : parcel.value("events").toArray())
                    if (oldest.isEmpty() || event.toObject().value("time").toString() < oldest)
                        events.append(event);
                fields.insert("events", events);
            }
            return store.update(number, fields);
        });
    }

    if (--m_pending > 0)
        return;
    if (const QDateTime pause = cainiaoPause(); pause.isValid()) {
        // iHerb's parcels may still have been read.
        if (m_failed < m_asked)
            stampChecked();
        setBlocked(pause);
    } else if (m_failed == m_asked) {
        m_trackingFailed = true;
        setError(tr("Couldn't get tracking from Cainiao. Check the internet connection, or press R to have Claude look instead."));
    } else {
        // Clear only our own message, never one a refresh left.
        if (m_trackingFailed)
            setError({});
        m_trackingFailed = false;
        stampChecked();
    }
    if (!refreshing())
        setProgress({});
    emit updatingChanged();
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
            // Reading a few pages doesn't need the user's default model,
            // which may be the most expensive one.
            "--model", "sonnet",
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
    // Claude may record parcels, never touch the Gmail connection.
    env.insert("PARCEL_REFRESH", "1");
    m_process.setProcessEnvironment(env);
    // The last two refreshes' logs, so a bad one can be compared with the
    // one before it.
    m_log.close();
    QFile::remove(logPath() + ".1");
    QFile::rename(logPath(), logPath() + ".1");
    m_log.setFileName(logPath());
    if (m_log.open(QIODevice::WriteOnly | QIODevice::Text))
        log("Refresh started: " + m_claude);
    // claude -p waits three seconds for input on stdin unless it has none.
    m_process.setStandardInputFile(QProcess::nullDevice());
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
        if (type == "system" && event.value("subtype") == "init") {
            log("Model: " + event.value("model").toString());
            continue;
        }
        if (type == "result") {
            m_result = event.value("result").toString().trimmed();
            log(QStringLiteral("Result (%1, %2 s, $%3): %4")
                    .arg(event.value("subtype").toString())
                    .arg(event.value("duration_ms").toDouble() / 1000, 0, 'f', 0)
                    .arg(event.value("total_cost_usd").toDouble(), 0, 'f', 2)
                    .arg(m_result));
            continue;
        }
        // What the tools answered: only failures are worth a line.
        if (type == "user") {
            for (const auto &value : event.value("message").toObject().value("content").toArray()) {
                const QJsonObject part = value.toObject();
                if (part.value("type") == "tool_result" && part.value("is_error").toBool()) {
                    const QJsonValue content = part.value("content");
                    const QString text = content.isString() ? content.toString()
                                                            : QString::fromUtf8(QJsonDocument(content.toArray()).toJson(QJsonDocument::Compact));
                    log("  tool error: " + text.simplified().left(400));
                }
            }
            continue;
        }
        if (type != "assistant")
            continue;
        // Show what Claude is doing: the page it opens, or what it says.
        for (const auto &value : event.value("message").toObject().value("content").toArray()) {
            const QJsonObject part = value.toObject();
            if (part.value("type") == "tool_use") {
                const QJsonObject input = part.value("input").toObject();
                const QString name = part.value("name").toString().section("__", -1);
                QString detail = input.value("url").toString();
                for (const QString key : {"command", "action", "text", "query"})
                    if (detail.isEmpty())
                        detail = input.value(key).toString();
                log("> " + name + (detail.isEmpty() ? QString() : ": " + detail.simplified().left(400)));
                const QString url = input.value("url").toString();
                if (!url.isEmpty())
                    setProgress(tr("Reading %1…").arg(QUrl(url).host()));
            } else if (part.value("type") == "text") {
                log(part.value("text").toString().trimmed());
                const QString text = part.value("text").toString().trimmed().section('\n', 0, 0);
                if (!text.isEmpty())
                    setProgress(text);
            }
        }
    }
}

void Backend::finished(int exitCode, QProcess::ExitStatus status) {
    log(m_cancelled ? QStringLiteral("Stopped by the user.")
                    : QStringLiteral("claude exited with %1%2").arg(exitCode).arg(status == QProcess::CrashExit ? " (crashed)" : ""));
    m_log.close();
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
    // What Claude just added gets its tracking from Cainiao.
    if (!m_cancelled)
        updateTracking();
}

void Backend::openTracking(const QString &number) const {
    QDesktopServices::openUrl(QUrl("https://parcelsapp.com/en/tracking/" + QUrl::toPercentEncoding(number)));
}

void Backend::openOrder(const QString &order) const {
    QDesktopServices::openUrl(QUrl("https://www.aliexpress.com/p/order/detail.html?orderId=" + QUrl::toPercentEncoding(order)));
}

void Backend::openParcel(const QVariantMap &parcel) const {
    const QString link = parcel.value("link").toString();
    if (link.startsWith("https://"))
        QDesktopServices::openUrl(QUrl(link));
    else if (parcel.value("source") == "iherb" && (parcel.value("unshipped").toBool() || parcel.value("untracked").toBool()))
        QDesktopServices::openUrl(QUrl("https://secure.iherb.com/myaccount/orders"));
    else if (parcel.value("source") == "amazon" && (parcel.value("untracked").toBool() || parcel.value("unshipped").toBool()))
        QDesktopServices::openUrl(QUrl("https://www.amazon.com/gp/your-account/order-details?orderID="
                                       + QUrl::toPercentEncoding(parcel.value("order").toString())));
    else if (parcel.value("unshipped").toBool() || parcel.value("untracked").toBool())
        openOrder(parcel.value("order").toString());
    else
        openTracking(parcel.value("number").toString());
}

QString Backend::logPath() const {
    return QFileInfo(m_dataPath).absolutePath() + "/refresh.log";
}

void Backend::openLog() const {
    if (!QFile::exists(logPath())) {
        const_cast<Backend *>(this)->setError(tr("There is no refresh log yet. It is written while R runs."));
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(logPath()));
}

void Backend::log(const QString &line) {
    if (!m_log.isOpen() || line.isEmpty())
        return;
    const QString stamp = QDateTime::currentDateTime().toString("HH:mm:ss");
    m_log.write((stamp + "  " + QString(line).replace('\n', "\n          ") + "\n").toUtf8());
    m_log.flush();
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
