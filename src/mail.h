#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>

class GoogleAuth;
class Store;

// New shop orders read from the shops' emails in Gmail instead of from their
// websites. Every folder counts, the trash too, since a filter may move these
// emails straight there.
// - AliExpress: "Order …: order confirmed" gives an order to wait for, and
//   "Package …: …" its tracking number, with the order in the email's links.
// - Amazon: "Ordered: …" and "Shipped: …" give the order, its expected date
//   and a link to Amazon's tracking page, but never the carrier's tracking
//   number: the order stays "untracked" until the user adds that number.
// - iHerb: "Order Confirmed #…" gives the order, and "Order Shipped #…" and
//   "Update on Your Order #…" its tracking number and carrier, in the link to
//   iHerb's tracking page, which Parcel then reads for the tracking.
namespace Mail {

// One item in a package, with the order it belongs to.
struct Item {
    QString order;
    QString name;
    QString image;
};

struct Notice {
    enum Kind { None, Ordered, Shipped, Package, Cancelled };
    Kind kind = None;
    QString shop;        // "aliexpress", "amazon" or "iherb"
    QStringList orders;  // the orders it is about: a package can hold several
    QString number;      // a package's tracking number
    QString name;        // the first item's title, shortened
    QString status;      // "pickup" or "delivered" when the subject says so
    QString summary;     // what the subject says happened, for a package
    QString eta;         // the expected delivery the email gives (Amazon, iHerb)
    QString link;        // the shop's tracking page for it (Amazon, iHerb)
    QString carrier;     // who delivers it, when the email says (iHerb)
    QString image;       // the first item's picture, on the shop's image server
    QList<Item> items;   // what is in a package, when the email lists it (AliExpress)
    QDateTime when;
};

// Reads one email. A notice of kind None is one Parcel has no use for.
Notice read(const QString &subject, const QString &html, const QDateTime &when, const QString &from = {});

// The first ordered item's picture in a shop's email: the shop's own product
// photo, never a logo, an icon or a "you may also like" item. Empty when the
// email has none.
QString imageIn(const QString &html, const QString &shop);

// A product title as the list shows it: its first few words. AliExpress cuts
// titles off mid-word, Amazon after a whole word.
QString shortName(const QString &title, bool cutInWord = true);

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

    // For `parcel mail show`: one message's subject, HTML and sender.
    void fetch(const QString &id);

signals:
    // listed: every id the search found; read: what the new ones said.
    void checked(const QSet<QString> &listed, const QList<Mail::Notice> &read, const QString &error);
    void fetched(const QString &subject, const QString &html, const QString &from, const QString &error);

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
