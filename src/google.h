#pragma once

#include <QDateTime>
#include <QNetworkAccessManager>
#include <QObject>
#include <QTcpServer>
#include <functional>

// Read-only access to the user's Gmail, the way a desktop app gets it from
// Google: the user signs in once in the browser (OAuth with PKCE, answered on a
// loopback port), and the refresh token that comes back is kept in the
// desktop keyring, never in a file. The OAuth client is the user's own: a
// "Desktop app" client from their Google Cloud project, saved as
// ~/.config/parcel/google-client.json (the JSON Google offers for download).
class GoogleAuth : public QObject {
    Q_OBJECT

public:
    static constexpr const char *scope = "https://www.googleapis.com/auth/gmail.readonly";

    // Tests pass their own client file and a file standing in for the keyring.
    explicit GoogleAuth(const QString &clientFile = {}, const QString &secretFile = {}, QObject *parent = nullptr);

    static QString defaultClientFile();
    QString clientFile() const { return m_clientFile; }

    bool connected() const { return !m_refreshToken.isEmpty() || !m_accessToken.isEmpty(); }
    bool connecting() const { return m_server.isListening(); }

    // Opens Google's sign-in page in the browser and waits for its answer.
    // Ends with connectedChanged, or failed with the reason.
    void connectAccount();
    void cancelConnect();
    // Forgets the token, and asks Google to revoke it.
    void disconnectAccount();

    // Calls back with a fresh access token, or an empty one and the reason.
    void withToken(const std::function<void(const QString &token, const QString &error)> &callback);

    // For tests: an access token that needs no refresh token.
    void setAccessToken(const QString &token, const QDateTime &expires);

signals:
    void connectedChanged();
    void connectingChanged();
    void failed(const QString &error);

private:
    struct Client {
        QString id, secret, authUri, tokenUri;
    };
    bool readClient(Client *client, QString *error) const;
    QString loadSecret() const;
    bool saveSecret(const QString &secret, QString *error) const;
    void clearSecret() const;
    void answer();
    void exchange(const QString &code);
    void finishConnect(const QString &error);

    QString m_clientFile;
    QString m_secretFile;
    QString m_refreshToken;
    QString m_accessToken;
    QDateTime m_expires;
    QNetworkAccessManager m_network;
    QTcpServer m_server;
    QString m_verifier;
    QString m_state;
    QString m_redirect;
    QList<std::function<void(const QString &, const QString &)>> m_waiting;
};
