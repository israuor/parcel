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
    return true;
}

bool Store::save(QString *error) const {
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    file.setDirectWriteFallback(false);
    QJsonObject root{{"parcels", m_parcels}};
    if (!m_lastRefresh.isEmpty())
        root.insert("lastRefresh", m_lastRefresh);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(root).toJson()) < 0 || !file.commit()) {
        if (error)
            *error = QStringLiteral("Can't save %1: %2").arg(m_path, file.errorString());
        return false;
    }
    return true;
}

int Store::indexOf(const QString &number) const {
    const QString wanted = normalized(number);
    for (int i = 0; i < m_parcels.size(); ++i)
        if (m_parcels[i].toObject().value("number").toString() == wanted)
            return i;
    return -1;
}

bool Store::add(const QString &number, const QString &name, const QString &source, const QString &order) {
    const QString n = normalized(number);
    if (n.isEmpty())
        return false;
    const int at = indexOf(n);
    QJsonObject parcel = at >= 0 ? m_parcels[at].toObject() : QJsonObject{{"number", n}, {"status", "pending"}};
    // Keep a name the user typed over one a shop page suggests later.
    if (!name.trimmed().isEmpty() && (at < 0 || parcel.value("name").toString().isEmpty()))
        parcel.insert("name", name.trimmed());
    if (!source.isEmpty() && (at < 0 || parcel.value("source").toString().isEmpty()))
        parcel.insert("source", source);
    if (!order.isEmpty())
        parcel.insert("order", order);
    if (at < 0) {
        parcel.insert("added", QDateTime::currentDateTime().toString(Qt::ISODate));
        m_parcels.append(parcel);
    } else {
        m_parcels[at] = parcel;
    }
    return true;
}

bool Store::update(const QString &number, const QJsonObject &fields) {
    const int at = indexOf(number);
    if (at < 0)
        return false;
    QJsonObject parcel = m_parcels[at].toObject();
    for (auto it = fields.begin(); it != fields.end(); ++it)
        if (it.key() != "number")
            parcel.insert(it.key(), it.value());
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
    m_parcels.removeAt(at);
    return true;
}
