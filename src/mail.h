#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>

class GoogleAuth;
class Store;

// New AliExpress orders and their tracking numbers, read from AliExpress's
// emails in Gmail instead of from its website: "Order …: order confirmed"
// gives an order to wait for, and "Package …: …" its tracking number, with
// the order in the email's links. Every folder counts, the trash too, since
// a filter may move these emails straight there.
namespace Mail {

struct Notice {
    enum Kind { None, Ordered, Shipped, Package, Cancelled };
    Kind kind = None;
    QStringList orders;  // the orders it is about: a package can hold several
    QString number;      // a package's tracking number
    QString name;        // the first item's title, shortened
    QString status;      // "pickup" or "delivered" when the subject says so
    QString summary;     // what the subject says happened, for a package
    QDateTime when;
};

// Reads one email. A notice of kind None is one Parcel has no use for.
Notice read(const QString &subject, const QString &html, const QDateTime &when);

// A product title as the list shows it: its first few words.
QString shortName(const QString &title);

// Applies notices, oldest first, the way a refresh would: a removed or
// archived parcel stays as it is, and an order last heard of more than
// `days` ago (Gmail empties its trash after 30), or already delivered,
// isn't added. Returns how many parcels were added or changed.
int apply(Store &store, QList<Notice> notices, const QDateTime &now, int days = 30);

} // namespace Mail

// Fetches AliExpress's emails from Gmail through its API, read-only.
class Gmail : public QObject {
    Q_OBJECT

public:
    // Tests pass a file:// folder holding messages.json (the list) and
    // messages/<id>.json (each message), as the API sends them.
    explicit Gmail(GoogleAuth *auth, const QString &apiBase = {}, QObject *parent = nullptr);

    static QString query(int days = 60);

    // Reads the emails not in `seen`. Ends with checked().
    void check(const QSet<QString> &seen);
    bool busy() const { return m_busy; }

    // For `parcel mail show`: one message's subject and HTML.
    void fetch(const QString &id);

signals:
    // listed: every id the search found; read: what the new ones said.
    void checked(const QSet<QString> &listed, const QList<Mail::Notice> &read, const QString &error);
    void fetched(const QString &subject, const QString &html, const QString &error);

private:
    QUrl listUrl(const QString &pageToken) const;
    QUrl messageUrl(const QString &id) const;
    void list(const QString &token, const QString &pageToken);
    void next(const QString &token);
    void finish(const QString &error);

    GoogleAuth *m_auth;
    QString m_base;
    QNetworkAccessManager m_network;
    bool m_busy = false;
    QSet<QString> m_seen;
    QSet<QString> m_listed;
    QStringList m_todo;
    QList<Mail::Notice> m_read;
};
