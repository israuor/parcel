#include "google.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>

namespace {

// The keyring entry: secret-tool finds it by these attributes.
const QStringList secretAttributes{"application", "parcel", "service", "gmail"};

QString randomText(int bytes) {
    QByteArray data(bytes, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(data.data()), bytes / 4);
    return QString::fromLatin1(data.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

const QByteArray answerPage =
    "<!DOCTYPE html><meta charset=utf-8><title>Parcel</title>"
    "<body style=\"font:16px sans-serif;margin:4em auto;max-width:30em\">"
    "<h1>Parcel</h1><p>%1</p><p>You can close this tab.</p></body>";

} // namespace

GoogleAuth::GoogleAuth(const QString &clientFile, const QString &secretFile, QObject *parent)
    : QObject(parent), m_clientFile(clientFile.isEmpty() ? defaultClientFile() : clientFile),
      // PARCEL_SECRET_FILE: a file in place of the keyring, for tests.
      m_secretFile(secretFile.isEmpty() ? qEnvironmentVariable("PARCEL_SECRET_FILE") : secretFile) {
    m_refreshToken = loadSecret();
    connect(&m_server, &QTcpServer::newConnection, this, &GoogleAuth::answer);
}

QString GoogleAuth::defaultClientFile() {
    if (const QString path = qEnvironmentVariable("PARCEL_GOOGLE_CLIENT"); !path.isEmpty())
        return path;
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/parcel/google-client.json";
}

bool GoogleAuth::readClient(Client *client, QString *error) const {
    QFile file(m_clientFile);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = tr("Parcel needs a Google OAuth client to read Gmail. Save your Desktop app client's JSON as %1.").arg(m_clientFile);
        return false;
    }
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    const QJsonObject installed = root.value(root.contains("installed") ? "installed" : "web").toObject();
    client->id = installed.value("client_id").toString();
    client->secret = installed.value("client_secret").toString();
    client->authUri = installed.value("auth_uri").toString("https://accounts.google.com/o/oauth2/auth");
    client->tokenUri = installed.value("token_uri").toString("https://oauth2.googleapis.com/token");
    if (client->id.isEmpty()) {
        *error = tr("%1 isn't a Google OAuth client file.").arg(m_clientFile);
        return false;
    }
    return true;
}

QString GoogleAuth::loadSecret() const {
    if (!m_secretFile.isEmpty()) {
        QFile file(m_secretFile);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).trimmed() : QString();
    }
    QProcess lookup;
    lookup.start("secret-tool", QStringList{"lookup"} + secretAttributes);
    if (!lookup.waitForFinished(10000) || lookup.exitCode() != 0)
        return {};
    return QString::fromUtf8(lookup.readAllStandardOutput()).trimmed();
}

bool GoogleAuth::saveSecret(const QString &secret, QString *error) const {
    if (!m_secretFile.isEmpty()) {
        QSaveFile file(m_secretFile);
        if (file.open(QIODevice::WriteOnly) && file.write(secret.toUtf8()) >= 0 && file.commit())
            return true;
        *error = file.errorString();
        return false;
    }
    QProcess store;
    store.start("secret-tool", QStringList{"store", "--label=Parcel: Gmail (read-only)"} + secretAttributes);
    if (!store.waitForStarted(5000)) {
        *error = tr("secret-tool isn't installed (package libsecret), so there's nowhere safe to keep the Gmail token.");
        return false;
    }
    store.write(secret.toUtf8());
    store.closeWriteChannel();
    // The keyring may ask to be unlocked first.
    if (!store.waitForFinished(120000) || store.exitCode() != 0) {
        *error = tr("The keyring didn't take the Gmail token: %1").arg(QString::fromUtf8(store.readAllStandardError()).trimmed());
        return false;
    }
    return true;
}

void GoogleAuth::clearSecret() const {
    if (!m_secretFile.isEmpty()) {
        QFile::remove(m_secretFile);
        return;
    }
    QProcess clear;
    clear.start("secret-tool", QStringList{"clear"} + secretAttributes);
    clear.waitForFinished(10000);
}

void GoogleAuth::setAccessToken(const QString &token, const QDateTime &expires) {
    m_accessToken = token;
    m_expires = expires;
    emit connectedChanged();
}

void GoogleAuth::connectAccount() {
    if (connecting())
        return;
    Client client;
    QString error;
    if (!readClient(&client, &error)) {
        emit failed(error);
        return;
    }
    if (!m_server.listen(QHostAddress::LocalHost)) {
        emit failed(tr("Couldn't wait for Google's answer: %1").arg(m_server.errorString()));
        return;
    }
    m_redirect = QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
    m_verifier = randomText(48);
    m_state = randomText(24);
    const QByteArray challenge = QCryptographicHash::hash(m_verifier.toLatin1(), QCryptographicHash::Sha256)
                                     .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    QUrl url(client.authUri);
    QUrlQuery query;
    query.addQueryItem("client_id", client.id);
    query.addQueryItem("redirect_uri", m_redirect);
    query.addQueryItem("response_type", "code");
    query.addQueryItem("scope", scope);
    query.addQueryItem("code_challenge", QString::fromLatin1(challenge));
    query.addQueryItem("code_challenge_method", "S256");
    // offline and consent: Google sends a refresh token every time.
    query.addQueryItem("access_type", "offline");
    query.addQueryItem("prompt", "consent");
    query.addQueryItem("state", m_state);
    url.setQuery(query);
    emit connectingChanged();
    // xdg-open rather than QDesktopServices: the command line has no GUI.
    if (!QProcess::startDetached("xdg-open", {url.toString(QUrl::FullyEncoded)})) {
        finishConnect(tr("Couldn't open the browser. Open this address yourself: %1").arg(url.toString(QUrl::FullyEncoded)));
        return;
    }
    // Nobody signs in after ten minutes.
    QPointer<GoogleAuth> self(this);
    const QString state = m_state;
    QTimer::singleShot(10 * 60 * 1000, this, [self, state] {
        if (self && self->connecting() && self->m_state == state)
            self->finishConnect(tr("Google sign-in took too long. Press G to try again."));
    });
}

void GoogleAuth::cancelConnect() {
    if (connecting())
        finishConnect(tr("Google sign-in was cancelled."));
}

void GoogleAuth::finishConnect(const QString &error) {
    const bool was = m_server.isListening();
    m_server.close();
    if (was)
        emit connectingChanged();
    if (!error.isEmpty())
        emit failed(error);
}

void GoogleAuth::answer() {
    while (QTcpSocket *socket = m_server.nextPendingConnection()) {
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
            const QByteArray request = socket->readAll();
            const QList<QByteArray> line = request.left(request.indexOf('\r')).split(' ');
            const QUrl url(QString::fromLatin1(line.value(1)));
            const QUrlQuery query(url);
            auto reply = [socket](const QString &text) {
                const QByteArray page = QString::fromUtf8(answerPage).arg(text.toHtmlEscaped()).toUtf8();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: "
                              + QByteArray::number(page.size()) + "\r\n\r\n" + page);
                socket->disconnectFromHost();
            };
            // The browser asks for an icon too, and other pages may knock.
            if (!query.hasQueryItem("state")) {
                socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
                socket->disconnectFromHost();
                return;
            }
            if (query.queryItemValue("state") != m_state) {
                reply(tr("This answer wasn't for Parcel's sign-in."));
                return;
            }
            if (query.hasQueryItem("error") || !query.hasQueryItem("code")) {
                reply(tr("Gmail wasn't connected."));
                finishConnect(tr("Google sign-in was cancelled."));
                return;
            }
            reply(tr("Parcel can now read your AliExpress emails."));
            exchange(query.queryItemValue("code"));
        });
    }
}

void GoogleAuth::exchange(const QString &code) {
    Client client;
    QString error;
    if (!readClient(&client, &error)) {
        finishConnect(error);
        return;
    }
    QUrlQuery form;
    form.addQueryItem("code", code);
    form.addQueryItem("client_id", client.id);
    form.addQueryItem("client_secret", client.secret);
    form.addQueryItem("redirect_uri", m_redirect);
    form.addQueryItem("grant_type", "authorization_code");
    form.addQueryItem("code_verifier", m_verifier);
    QNetworkRequest request{QUrl(client.tokenUri)};
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    request.setTransferTimeout(30000);
    QNetworkReply *reply = m_network.post(request, form.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        const QString refresh = answer.value("refresh_token").toString();
        QString error;
        if (refresh.isEmpty()) {
            const QString why = answer.value("error_description").toString(answer.value("error").toString(reply->errorString()));
            finishConnect(tr("Google didn't give Parcel access: %1").arg(why));
            return;
        }
        if (!saveSecret(refresh, &error)) {
            finishConnect(error);
            return;
        }
        m_refreshToken = refresh;
        m_accessToken = answer.value("access_token").toString();
        m_expires = QDateTime::currentDateTime().addSecs(answer.value("expires_in").toInt(3600));
        finishConnect({});
        emit connectedChanged();
    });
}

void GoogleAuth::disconnectAccount() {
    const QString token = m_refreshToken;
    clearSecret();
    m_refreshToken.clear();
    m_accessToken.clear();
    emit connectedChanged();
    if (token.isEmpty())
        return;
    QNetworkRequest request(QUrl("https://oauth2.googleapis.com/revoke"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    QNetworkReply *reply = m_network.post(request, "token=" + QUrl::toPercentEncoding(token));
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}

void GoogleAuth::withToken(const std::function<void(const QString &, const QString &)> &callback) {
    if (!m_accessToken.isEmpty() && QDateTime::currentDateTime().secsTo(m_expires) > 60) {
        callback(m_accessToken, {});
        return;
    }
    if (m_refreshToken.isEmpty()) {
        callback({}, tr("Gmail isn't connected. Press G to connect it."));
        return;
    }
    m_waiting << callback;
    if (m_waiting.size() > 1)
        return;

    auto done = [this](const QString &token, const QString &error) {
        const auto waiting = m_waiting;
        m_waiting.clear();
        for (const auto &call : waiting)
            call(token, error);
    };
    Client client;
    QString error;
    if (!readClient(&client, &error)) {
        done({}, error);
        return;
    }
    QUrlQuery form;
    form.addQueryItem("client_id", client.id);
    form.addQueryItem("client_secret", client.secret);
    form.addQueryItem("refresh_token", m_refreshToken);
    form.addQueryItem("grant_type", "refresh_token");
    QNetworkRequest request{QUrl(client.tokenUri)};
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    request.setTransferTimeout(30000);
    QNetworkReply *reply = m_network.post(request, form.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply, done] {
        reply->deleteLater();
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        if (answer.contains("access_token")) {
            m_accessToken = answer.value("access_token").toString();
            m_expires = QDateTime::currentDateTime().addSecs(answer.value("expires_in").toInt(3600));
            done(m_accessToken, {});
            return;
        }
        // Withdrawn in the Google account, or expired: only signing in again helps.
        if (answer.value("error").toString() == "invalid_grant") {
            clearSecret();
            m_refreshToken.clear();
            emit connectedChanged();
            done({}, tr("Gmail access has expired or was withdrawn. Press G to connect again."));
            return;
        }
        done({}, tr("Couldn't reach Google: %1").arg(answer.value("error_description").toString(reply->errorString())));
    });
}
