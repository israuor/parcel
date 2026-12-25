#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// The tracked parcels, kept in one JSON file that the window and the command
// line (which Claude drives during a refresh) both read and write. Every
// change reads the file first and saves it atomically, so the two never
// overwrite each other's work.
class Store {
public:
    // Tests and agents can point it elsewhere with PARCEL_DATA.
    static QString defaultPath();

    explicit Store(const QString &path = defaultPath()) : m_path(path) {}

    QString path() const { return m_path; }

    // Reads the file; a missing file is an empty list, a broken one an error.
    bool load(QString *error = nullptr);
    bool save(QString *error = nullptr) const;

    QJsonArray parcels() const { return m_parcels; }
    QString lastRefresh() const { return m_lastRefresh; }
    void setLastRefresh(const QString &when) { m_lastRefresh = when; }
    // Until when Cainiao is left alone, after it asked for a CAPTCHA. Kept
    // in the file, so closing and opening the window doesn't ask sooner.
    QString cainiaoPause() const { return m_cainiaoPause; }
    void setCainiaoPause(const QString &until) { m_cainiaoPause = until; }

    // Finds a parcel by its number, or by a number it had before.
    int indexOf(const QString &number) const;
    // The package now travels under a new number: the parcel takes it and
    // keeps the old one among its "formerNumbers". When the new number is
    // already listed on its own (its email came first), the two become one
    // entry: this parcel's name, items, picture and dates, with the other's
    // numbers and items added.
    bool renumber(const QString &from, const QString &to);
    // Adds a parcel, or fills in the name, source and order of one already
    // there. Returns false only for an empty number.
    bool add(const QString &number, const QString &name, const QString &source, const QString &order);
    // Sets the given fields of a parcel (status, summary, carrier, name,
    // events, …; null removes one) and stamps it as updated now, unless
    // `stamp` is false.
    bool update(const QString &number, const QJsonObject &fields, bool stamp = true);
    // An order the shop hasn't shipped: tracked under its order number,
    // marked "unshipped", until add() is given a tracking number for the
    // same order and takes its place. Amazon orders stay under their order
    // number after shipping too, marked "untracked", until then.
    bool addOrder(const QString &order, const QString &name, const QString &source);
    // Drops an order still waiting to ship (it shipped in another order's
    // package, or was cancelled), without remembering it as removed.
    bool dropOrder(const QString &order);
    // One package can hold several orders. Records what is in it as the
    // parcel's "items", each {order, name, image}; an order that was waiting
    // brings the name and picture it had, and waits no more. Orders already
    // recorded stay as they are, and a lone item isn't worth a list.
    bool addItems(const QString &number, const QJsonArray &items);
    // Whether a parcel is this order, or holds it among its items.
    static bool holds(const QJsonObject &parcel, const QString &order);
    // Removes a parcel and remembers its number and orders, so a refresh
    // doesn't bring it back from the shop's order list.
    bool remove(const QString &number);
    QJsonArray removed() const { return m_removed; }
    bool wasRemoved(const QString &number, const QString &order) const;
    // Lets a removed number be tracked again: the user added it back.
    void forget(const QString &number);
    // Moves a parcel to the archive or back. Unlike update, it leaves the
    // tracking's "updated" time alone.
    bool setArchived(const QString &number, bool archived);

    static QString normalized(const QString &number);
    static const QStringList &statuses();

private:
    QString m_path;
    QJsonArray m_parcels;
    QString m_lastRefresh;
    QString m_cainiaoPause;
    QJsonArray m_removed;
};
