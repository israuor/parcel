#include "store.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

QString Store::defaultPath() {
    if (const QString path = qEnvironmentVariable("PARCEL_DATA"); !path.isEmpty())
        return path;
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/parcel/parcels.json";
}

const QStringList &Store::statuses() {
    static const QStringList list{"pending", "transit", "pickup", "delivered", "problem"};
    return list;
}

QString Store::normalized(const QString &number) {
    QString out;
    for (const QChar c : number)
        if (!c.isSpace())
            out += c.toUpper();
    return out;
}

bool Store::load(QString *error) {
    m_parcels = {};
    m_lastRefresh.clear();
    m_cainiaoPause.clear();
    m_removed = {};
    QFile file(m_path);
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("Can't read %1: %2").arg(m_path, file.errorString());
        return false;
    }
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("%1 is not valid JSON").arg(m_path);
        return false;
    }
    m_parcels = doc.object().value("parcels").toArray();
    m_lastRefresh = doc.object().value("lastRefresh").toString();
    m_cainiaoPause = doc.object().value("cainiaoPausedUntil").toString();
    m_removed = doc.object().value("removed").toArray();
    return true;
}

bool Store::save(QString *error) const {
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    file.setDirectWriteFallback(false);
    QJsonObject root{{"parcels", m_parcels}};
    if (!m_lastRefresh.isEmpty())
        root.insert("lastRefresh", m_lastRefresh);
    if (!m_cainiaoPause.isEmpty())
        root.insert("cainiaoPausedUntil", m_cainiaoPause);
    if (!m_removed.isEmpty())
        root.insert("removed", m_removed);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit()) {
        if (error)
            *error = QStringLiteral("Can't save %1: %2").arg(m_path, file.errorString());
        return false;
    }
    return true;
}

int Store::indexOf(const QString &number) const {
    const QString wanted = normalized(number);
    if (wanted.isEmpty())
        return -1;
    for (int i = 0; i < m_parcels.size(); ++i)
        if (m_parcels[i].toObject().value("number").toString() == wanted)
            return i;
    for (int i = 0; i < m_parcels.size(); ++i)
        if (m_parcels[i].toObject().value("formerNumbers").toArray().contains(wanted))
            return i;
    return -1;
}

bool Store::renumber(const QString &from, const QString &to) {
    const QString n = normalized(to);
    const int at = indexOf(from);
    if (n.isEmpty() || at < 0)
        return false;
    QJsonObject parcel = m_parcels[at].toObject();
    const QString old = parcel.value("number").toString();
    if (old == n)
        return false;
    QJsonArray former = parcel.value("formerNumbers").toArray();
    if (!former.contains(old))
        former.append(old);
    int other = -1;
    for (int i = 0; i < m_parcels.size(); ++i)
        if (i != at && m_parcels[i].toObject().value("number").toString() == n)
            other = i;
    if (other >= 0) {
        const QJsonObject twin = m_parcels[other].toObject();
        for (const auto &number : twin.value("formerNumbers").toArray())
            if (!former.contains(number) && number.toString() != n)
                former.append(number);
        QJsonArray items = parcel.value("items").toArray();
        for (const auto &item : twin.value("items").toArray()) {
            const QString order = item.toObject().value("order").toString();
            bool known = false;
            for (const auto &mine : items)
                known = known || mine.toObject().value("order").toString() == order;
            if (!known)
                items.append(item);
        }
        if (!items.isEmpty())
            parcel.insert("items", items);
        // What this entry lacks, the other one may know.
        for (const QString &key : {"name", "order", "source", "image", "carrier", "eta", "link"})
            if (parcel.value(key).toString().isEmpty() && !twin.value(key).toString().isEmpty())
                parcel.insert(key, twin.value(key));
        // The newer number's tracking is the one that goes on.
        if (twin.value("updated").toString() >= parcel.value("updated").toString())
            for (const QString &key : {"status", "summary", "events", "updated", "tracker"})
                if (twin.contains(key))
                    parcel.insert(key, twin.value(key));
        if (twin.value("added").toString() < parcel.value("added").toString())
            parcel.insert("added", twin.value("added"));
    }
    parcel.insert("number", n);
    parcel.insert("formerNumbers", former);
    m_parcels[at] = parcel;
    if (other >= 0)
        m_parcels.removeAt(other);
    return true;
}

bool Store::add(const QString &number, const QString &name, const QString &source, const QString &order) {
    const QString n = normalized(number);
    if (n.isEmpty())
        return false;
    int at = indexOf(n);
    // The order has shipped: its tracking number replaces the order number
    // it waited under, keeping its name, expected date and when it was added.
    if (at < 0 && !order.isEmpty()) {
        for (int i = 0; i < m_parcels.size(); ++i) {
            QJsonObject waiting = m_parcels[i].toObject();
            if ((waiting.value("unshipped").toBool() || waiting.value("untracked").toBool())
                && waiting.value("order").toString() == order) {
                waiting.insert("number", n);
                waiting.remove("unshipped");
                waiting.remove("untracked");
                waiting.remove("link");
                waiting.remove("summary");
                m_parcels[i] = waiting;
                at = i;
                break;
            }
        }
    }
    QJsonObject parcel = at >= 0 ? m_parcels[at].toObject() : QJsonObject{{"number", n}, {"status", "pending"}};
    // Another order in a package that is already tracked joins it.
    const QString first = parcel.value("order").toString();
    const bool joins = !order.isEmpty() && !first.isEmpty() && first != order;
    // Keep a name the user typed over one a shop page suggests later.
    if (!name.trimmed().isEmpty() && (at < 0 || parcel.value("name").toString().isEmpty()))
        parcel.insert("name", name.trimmed());
    if (!source.isEmpty() && (at < 0 || parcel.value("source").toString().isEmpty()))
        parcel.insert("source", source);
    if (!order.isEmpty() && !joins)
        parcel.insert("order", order);
    if (at < 0) {
        parcel.insert("added", QDateTime::currentDateTime().toString(Qt::ISODate));
        m_parcels.append(parcel);
    } else {
        m_parcels[at] = parcel;
    }
    if (joins)
        addItems(n, {QJsonObject{{"order", order}, {"name", name.trimmed()}}});
    return true;
}

bool Store::holds(const QJsonObject &parcel, const QString &order) {
    if (order.isEmpty())
        return false;
    if (parcel.value("order").toString() == order)
        return true;
    for (const auto &item : parcel.value("items").toArray())
        if (item.toObject().value("order").toString() == order)
            return true;
    return false;
}

bool Store::addItems(const QString &number, const QJsonArray &items) {
    int at = indexOf(number);
    if (at < 0)
        return false;
    const QJsonObject parcel = m_parcels[at].toObject();
    const QString own = parcel.value("order").toString();
    QJsonArray all = parcel.value("items").toArray();
    QStringList known;
    for (const auto &value : all)
        known << value.toObject().value("order").toString();

    // Adds an order's items, the first one named and pictured as the list
    // already showed that order.
    auto take = [&](const QString &order, const QJsonObject &shown) {
        bool first = true;
        for (const auto &value : items) {
            QJsonObject item = value.toObject();
            if (item.value("order").toString() != order)
                continue;
            if (first)
                for (const QString key : {"name", "image"})
                    if (!shown.value(key).toString().isEmpty())
                        item.insert(key, shown.value(key));
            first = false;
            all.append(item);
        }
        if (first)
            all.append(QJsonObject{{"order", order}, {"name", shown.value("name").toString()}, {"image", shown.value("image").toString()}});
        known << order;
    };

    // The order the parcel is listed under comes first.
    if (!own.isEmpty() && !known.contains(own))
        take(own, parcel);
    for (const auto &value : items) {
        const QString order = value.toObject().value("order").toString();
        if (order.isEmpty() || known.contains(order))
            continue;
        QJsonObject waiting;
        for (const auto &other : m_parcels) {
            const QJsonObject p = other.toObject();
            if ((p.value("unshipped").toBool() || p.value("untracked").toBool()) && p.value("order").toString() == order)
                waiting = p;
        }
        take(order, waiting);
    }
    for (const auto &value : items)
        dropOrder(value.toObject().value("order").toString());
    return all.size() < 2 || update(number, {{"items", all}}, false);
}

bool Store::addOrder(const QString &order, const QString &name, const QString &source) {
    const QString n = normalized(order);
    if (n.isEmpty())
        return false;
    for (const auto &value : m_parcels)
        if (value.toObject().value("number").toString() == n || holds(value.toObject(), order))
            return true;
    QJsonObject parcel{{"number", n}, {"order", order}, {"status", "pending"}, {"unshipped", true},
                       {"added", QDateTime::currentDateTime().toString(Qt::ISODate)}};
    if (!name.trimmed().isEmpty())
        parcel.insert("name", name.trimmed());
    if (!source.isEmpty())
        parcel.insert("source", source);
    m_parcels.append(parcel);
    return true;
}

bool Store::dropOrder(const QString &order) {
    for (int i = 0; i < m_parcels.size(); ++i) {
        const QJsonObject parcel = m_parcels[i].toObject();
        if ((parcel.value("unshipped").toBool() || parcel.value("untracked").toBool())
            && parcel.value("order").toString() == order) {
            m_parcels.removeAt(i);
            return true;
        }
    }
    return false;
}

bool Store::update(const QString &number, const QJsonObject &fields, bool stamp) {
    const int at = indexOf(number);
    if (at < 0)
        return false;
    QJsonObject parcel = m_parcels[at].toObject();
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (it.key() == "number")
            continue;
        if (it.value().isNull())
            parcel.remove(it.key());
        else
            parcel.insert(it.key(), it.value());
    }
    if (stamp)
        parcel.insert("updated", QDateTime::currentDateTime().toString(Qt::ISODate));
    m_parcels[at] = parcel;
    return true;
}

bool Store::setArchived(const QString &number, bool archived) {
    const int at = indexOf(number);
    if (at < 0)
        return false;
    QJsonObject parcel = m_parcels[at].toObject();
    if (archived)
        parcel.insert("archived", true);
    else
        parcel.remove("archived");
    m_parcels[at] = parcel;
    return true;
}

bool Store::remove(const QString &number) {
    const int at = indexOf(number);
    if (at < 0)
        return false;
    const QJsonObject parcel = m_parcels[at].toObject();
    forget(number);
    QJsonObject entry{{"number", parcel.value("number")}};
    if (parcel.contains("order"))
        entry.insert("order", parcel.value("order"));
    m_removed.append(entry);
    // Its earlier numbers too: an old email about one doesn't bring it back.
    for (const auto &number : parcel.value("formerNumbers").toArray())
        m_removed.append(QJsonObject{{"number", number}});
    // The other orders in the package go with it.
    QStringList orders{parcel.value("order").toString()};
    for (const auto &value : parcel.value("items").toArray()) {
        const QString order = value.toObject().value("order").toString();
        if (order.isEmpty() || orders.contains(order))
            continue;
        orders << order;
        m_removed.append(QJsonObject{{"number", parcel.value("number")}, {"order", order}});
    }
    m_parcels.removeAt(at);
    return true;
}

bool Store::wasRemoved(const QString &number, const QString &order) const {
    const QString n = normalized(number);
    for (const auto &value : m_removed) {
        const QJsonObject entry = value.toObject();
        if (entry.value("number").toString() == n || (!order.isEmpty() && entry.value("order").toString() == order))
            return true;
    }
    return false;
}

void Store::forget(const QString &number) {
    const QString n = normalized(number);
    for (int i = m_removed.size() - 1; i >= 0; --i)
        if (m_removed[i].toObject().value("number").toString() == n)
            m_removed.removeAt(i);
}
