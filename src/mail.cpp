#include "mail.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QUrlQuery>
#include <algorithm>

#include "google.h"
#include "iherb.h"
#include "store.h"

namespace {

QStringList ordersIn(const QString &html) {
    QStringList orders;
    // Package emails link to the tracking page with o_ids=<order>[,<order>…];
    // order emails to the order with orderId=<order>.
    static const QRegularExpression ids(QStringLiteral("o_ids=([0-9]+(?:(?:,|%2C|%2c)[0-9]+)*)"));
    static const QRegularExpression single(QStringLiteral("orderId=([0-9]{8,})"));
    for (auto it = ids.globalMatch(html); it.hasNext();)
        for (const QString &order : it.next().captured(1).replace("%2C", ",", Qt::CaseInsensitive).split(',', Qt::SkipEmptyParts))
            if (!orders.contains(order))
                orders << order;
    if (orders.isEmpty())
        for (auto it = single.globalMatch(html); it.hasNext();)
            if (const QString order = it.next().captured(1); !orders.contains(order))
                orders << order;
    return orders;
}

// The first item's title: AliExpress shows it cut short, ending in "...",
// beside the item's picture. Older emails name it in the picture's alt text.
QString titleIn(const QString &html) {
    static const QRegularExpression text(QStringLiteral(">([^<>]{10,})<"));
    for (auto it = text.globalMatch(html); it.hasNext();) {
        const QString t = QTextDocumentFragment::fromHtml(it.next().captured(1)).toPlainText().simplified();
        if (t.size() >= 10 && (t.endsWith("...") || t.endsWith(QChar(0x2026))))
            return t;
    }
    static const QRegularExpression alt(QStringLiteral("<img[^>]*\\balt=\"([^\"]{8,})\""),
                                        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression banner(QStringLiteral("aliexpress|logo|banner|app store|google play|icon"),
                                           QRegularExpression::CaseInsensitiveOption);
    for (auto it = alt.globalMatch(html); it.hasNext();) {
        const QString t = QTextDocumentFragment::fromHtml(it.next().captured(1)).toPlainText().simplified();
        // Logos and banners are named, not described.
        if (t.count(' ') >= 2 && !banner.match(t).hasMatch())
            return t;
    }
    return {};
}

QString summaryOf(QString rest) {
    rest = rest.trimmed();
    if (rest.startsWith(':'))
        rest = rest.mid(1).trimmed();
    for (const QString prefix : {"has ", "is "})
        if (rest.startsWith(prefix))
            rest = rest.mid(prefix.size());
    if (rest.isEmpty() || rest == "an update")
        return {};
    rest[0] = rest[0].toUpper();
    return rest;
}

} // namespace

QString Mail::shortName(const QString &title, bool cutInWord) {
    QString text = title.simplified();
    // AliExpress cuts titles off, often mid-word: drop the cut word.
    const bool cut = text.endsWith("...") || text.endsWith(QChar(0x2026));
    if (cut) {
        text.chop(text.endsWith("...") ? 3 : 1);
        // "Bonnet Gri..." is cut in a word, "Emblem ..." after one.
        if (cutInWord && !text.endsWith(' ') && text.contains(' '))
            text = text.left(text.lastIndexOf(' '));
    }
    // Item titles are keyword lists: the start says what it is, without the
    // sales words and the count.
    static const QRegularExpression filler(QStringLiteral("\\b(high quality|hot sale|brand new|new|original|genuine|\\d+\\s*(pcs|pc|pieces|sets?)|\\d{4})\\b"),
                                           QRegularExpression::CaseInsensitiveOption);
    text.remove(filler);
    text = text.section(QRegularExpression(QStringLiteral("[,|/*()\\[\\]+]| - ")), 0, 0).simplified();
    QStringList words = text.split(' ', Qt::SkipEmptyParts);
    while (words.size() > 6)
        words.removeLast();
    static const QStringList dangling{"for", "with", "and", "of", "to", "in", "the", "a", "&"};
    while (words.size() > 1 && dangling.contains(words.last().toLower()))
        words.removeLast();
    return words.join(' ');
}

namespace {

QStringList textsIn(const QString &html) {
    QStringList texts;
    static const QRegularExpression text(QStringLiteral(">([^<>]+)<"));
    for (auto it = text.globalMatch(html); it.hasNext();) {
        const QString t = QTextDocumentFragment::fromHtml(it.next().captured(1)).toPlainText().simplified();
        if (!t.isEmpty())
            texts << t;
    }
    return texts;
}

// "Arriving March 9", or "Your package will arrive by" and then the date.
QString etaIn(const QStringList &texts) {
    static const QRegularExpression arriving(QStringLiteral("^(?:Arriving:?|Your package will arrive by:?|Arrives:?)\\s*(.*)$"),
                                             QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression date(QStringLiteral("\\b(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)[a-z]*\\.? \\d|today|tomorrow"),
                                         QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < texts.size(); ++i) {
        const auto match = arriving.match(texts[i]);
        if (!match.hasMatch())
            continue;
        const QString eta = match.captured(1).isEmpty() ? texts.value(i + 1) : match.captured(1);
        if (date.match(eta).hasMatch() && eta.size() < 50)
            return eta;
    }
    return {};
}

Mail::Notice readAmazon(const QString &s, const QString &html, Mail::Notice notice) {
    using Mail::Notice;
    notice.shop = "amazon";
    static const QRegularExpression orderId(QStringLiteral("\\b(\\d{3}-\\d{7}-\\d{7})\\b"));
    const auto order = orderId.match(s).hasMatch() ? orderId.match(s) : orderId.match(html);
    if (!order.hasMatch())
        return notice;
    notice.orders = {order.captured(1)};

    static const QRegularExpression quoted(QStringLiteral("\"(.+?)\""));
    const QString lower = s.toLower();
    if (lower.contains("cancel") || lower.startsWith("refund")) {
        notice.kind = Notice::Cancelled;
        return notice;
    }
    if (lower.startsWith("ordered:") || (lower.startsWith("your amazon.com order of") && !lower.contains("shipped"))) {
        notice.kind = Notice::Ordered;
    } else if (lower.startsWith("shipped:") || lower.contains("has shipped")) {
        notice.kind = Notice::Shipped;
        notice.status = "transit";
        notice.summary = QStringLiteral("Shipped");
    } else if (lower.startsWith("out for delivery:")) {
        notice.kind = Notice::Shipped;
        notice.status = "transit";
        notice.summary = QStringLiteral("Out for delivery");
    } else if (lower.startsWith("delivered:")) {
        notice.kind = Notice::Shipped;
        notice.status = "delivered";
        notice.summary = QStringLiteral("Delivered");
    } else {
        return notice;
    }
    notice.name = Mail::shortName(quoted.match(s).captured(1), false);
    notice.eta = etaIn(textsIn(html));
    // Amazon's tracking page for the shipment, from inside its redirect links.
    const QString links = QUrl::fromPercentEncoding(html.toUtf8());
    static const QRegularExpression shipment(QStringLiteral("shipmentId=([A-Za-z0-9]+)"));
    static const QRegularExpression index(QStringLiteral("packageIndex=(\\d+)"));
    if (const auto match = shipment.match(links); match.hasMatch())
        notice.link = QStringLiteral("https://www.amazon.com/progress-tracker/package?orderId=%1&shipmentId=%2&packageIndex=%3")
                          .arg(notice.orders.first(), match.captured(1), index.match(links).captured(1).isEmpty() ? "0" : index.match(links).captured(1));
    return notice;
}

// iHerb names items "Brand, Product, Size": the product says what it is.
QString iherbName(const QString &item) {
    const QStringList parts = item.split(',', Qt::SkipEmptyParts);
    for (int i = 1; i < parts.size(); ++i)
        if (parts[i].trimmed().count(' ') >= 1)
            return Mail::shortName(parts[i], false);
    return Mail::shortName(item, false);
}

QString after(const QStringList &texts, const QString &label) {
    const int at = texts.indexOf(label);
    return at >= 0 ? texts.value(at + 1) : QString();
}

Mail::Notice readIHerb(const QString &s, const QString &html, Mail::Notice notice) {
    using Mail::Notice;
    notice.shop = "iherb";
    static const QRegularExpression order(QStringLiteral("#\\s*(\\d{6,12})(?:-\\d+)?"));
    const auto match = order.match(s);
    if (!match.hasMatch())
        return notice;
    notice.orders = {match.captured(1)};
    const QString lower = s.toLower();
    if (lower.contains("cancel")) {
        notice.kind = Notice::Cancelled;
        return notice;
    }
    if (lower.startsWith("order confirmed"))
        notice.kind = Notice::Ordered;
    else if (lower.startsWith("order shipped") || lower.startsWith("update on your order"))
        notice.kind = Notice::Package;
    else
        return notice;

    const QStringList texts = textsIn(html);
    if (notice.kind == Notice::Ordered)
        notice.name = iherbName(after(texts, "Order Details"));
    notice.eta = after(texts, "Estimated arrival:");
    notice.carrier = after(texts, "Shipped via:");

    // The tracking page link holds the order (with its shipment), the
    // tracking number and the country.
    QString links = QUrl::fromPercentEncoding(html.toUtf8());
    links.replace("&amp;", "&");
    static const QRegularExpression page(QStringLiteral("carrierTracking\\?orderNumber=([0-9]+(?:-[0-9]+)?)&trackingNumber=([A-Za-z0-9]+)(?:&countryCode=([A-Z]{2}))?"));
    const auto link = page.match(links);
    if (notice.kind == Notice::Package) {
        if (!link.hasMatch()) {
            // Shipped, but no number to follow yet.
            notice.kind = Notice::Shipped;
            return notice;
        }
        notice.number = link.captured(2).toUpper();
        notice.link = IHerb::page(link.captured(1), notice.number, link.captured(3)).toString();
        const QString body = texts.join(' ').toLower();
        notice.status = body.contains("pick-up location") || body.contains("awaiting pick") ? "pickup" : "transit";
        if (lower.startsWith("order shipped"))
            notice.summary = QStringLiteral("Shipped");
    }
    return notice;
}

} // namespace

QString Mail::imageIn(const QString &html, const QString &shop) {
    // Each shop's product photos, in the order the email lists them: the
    // ordered items come first, recommendations after them.
    static const QRegularExpression aliexpress(QStringLiteral("https://ae-pic[a-z0-9-]*\\.aliexpress-media\\.com/kf/[A-Za-z0-9]+\\.(?:jpg|jpeg|png|webp)(?=[\"'])"));
    static const QRegularExpression alicdn(QStringLiteral("https://ae0[0-9]\\.alicdn\\.com/kf/[A-Za-z0-9]+\\.(?:jpg|jpeg|png|webp)(?=[\"'])"));
    static const QRegularExpression amazon(QStringLiteral("https://m\\.media-amazon\\.com/images/I/[A-Za-z0-9+%-]+(?:\\._[A-Za-z0-9_,]+_)?\\.(?:jpg|jpeg|png)"));
    static const QRegularExpression iherb(QStringLiteral("https://s3\\.images-iherb\\.com/[a-z]{3}/[a-z]{3}[0-9]+/m/[0-9]+\\.jpg"));
    QString found;
    if (shop == "amazon") {
        found = amazon.match(html).captured(0);
        // A bigger picture than the email's thumbnail, from the same server.
        found.replace(QRegularExpression(QStringLiteral("\\._[A-Za-z0-9_,]+_\\.")), "._SL300_.");
    } else if (shop == "iherb") {
        // The email's own size: the large one is over a megabyte.
        found = iherb.match(html).captured(0);
    } else {
        // The item's photo sits right before its title (the text cut off
        // with "..."); banners come earlier.
        static const QRegularExpression title(QStringLiteral(">[^<>]{7,}(?:\\.\\.\\.|\\x{2026})\\s*<"));
        const auto cut = title.match(html);
        const qsizetype before = cut.hasMatch() ? cut.capturedStart() : html.size();
        for (const QRegularExpression *server : {&aliexpress, &alicdn})
            for (auto it = server->globalMatch(html); it.hasNext();) {
                const auto match = it.next();
                if (match.capturedStart() > before && !found.isEmpty())
                    break;
                found = match.captured(0);
                if (match.capturedStart() > before)
                    break;
            }
        // Its server sends WebP for the bare address, a small JPEG for this.
        if (!found.isEmpty())
            found += "_220x220.jpg";
    }
    return found;
}

namespace {

// What a "Package" email lists: each item is a link with its order, then its
// photo, then its title. A title without a link and photo of its own is
// something else, such as a recommendation.
QList<Mail::Item> itemsIn(const QString &html) {
    static const QRegularExpression title(QStringLiteral(">([^<>]{7,}(?:\\.\\.\\.|\\x{2026}))\\s*<"));
    static const QRegularExpression link(QStringLiteral("o_ids=([0-9]+)(?![0-9]|,|%2C)"), QRegularExpression::CaseInsensitiveOption);
    QList<Mail::Item> items;
    qsizetype from = 0;
    for (auto it = title.globalMatch(html); it.hasNext();) {
        const auto match = it.next();
        const QString part = html.mid(from, match.capturedEnd() - from);
        from = match.capturedEnd() - 1;
        Mail::Item item;
        for (auto links = link.globalMatch(part); links.hasNext();)
            item.order = links.next().captured(1);
        item.image = Mail::imageIn(part, "aliexpress");
        item.name = Mail::shortName(QTextDocumentFragment::fromHtml(match.captured(1)).toPlainText());
        if (!item.order.isEmpty() && !item.image.isEmpty())
            items << item;
    }
    return items;
}

} // namespace

Mail::Notice Mail::read(const QString &subject, const QString &html, const QDateTime &when, const QString &from) {
    Notice notice;
    notice.when = when;
    const QString s = subject.simplified();
    if (from.contains("amazon.", Qt::CaseInsensitive) || s.contains("Amazon.com")) {
        notice = readAmazon(s, html, notice);
        notice.image = imageIn(html, "amazon");
        return notice;
    }
    if (from.contains("iherb.com", Qt::CaseInsensitive) || html.contains("iherb.com/tr/carrierTracking")) {
        notice = readIHerb(s, html, notice);
        notice.image = imageIn(html, "iherb");
        return notice;
    }
    notice.shop = "aliexpress";

    static const QRegularExpression package(QStringLiteral("^Package ([A-Z0-9]{6,40})\\b(.*)$"));
    static const QRegularExpression order(QStringLiteral("\\border\\s+(?:no\\.\\s*)?([0-9]{10,20})\\b"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (const auto match = package.match(s); match.hasMatch()) {
        notice.kind = Notice::Package;
        notice.number = match.captured(1);
        notice.orders = ordersIn(html);
        notice.items = itemsIn(html);
        const QString rest = match.captured(2).toLower();
        notice.status = rest.contains("delivered") ? "delivered"
                        : rest.contains("pickup") || rest.contains("pick up") ? "pickup"
                                                                                : "transit";
        notice.summary = summaryOf(match.captured(2));
    } else if (const auto match = order.match(s); match.hasMatch()) {
        const QString lower = s.toLower();
        if (lower.contains("cancel") || lower.contains("closed") || lower.contains("refund"))
            notice.kind = Notice::Cancelled;
        else if (lower.contains("confirm") || lower.contains("paid"))
            notice.kind = Notice::Ordered;
        else if (lower.contains("shipped") || lower.contains("on the way") || lower.contains("delivery update"))
            notice.kind = Notice::Shipped;
        else
            return notice;
        notice.orders = {match.captured(1)};
    } else {
        return notice;
    }
    notice.name = shortName(titleIn(html));
    notice.image = imageIn(html, "aliexpress");
    return notice;
}

namespace {

int indexOfOrder(const QJsonArray &parcels, const QString &order, bool waitingOnly) {
    for (int i = 0; i < parcels.size(); ++i) {
        const QJsonObject p = parcels[i].toObject();
        if ((Store::holds(p, order) || p.value("number").toString() == order)
            && (!waitingOnly || p.value("unshipped").toBool() || p.value("untracked").toBool()))
            return i;
    }
    return -1;
}

// An Amazon order is tracked under its order number, "untracked", until the
// user adds the carrier's tracking number; until then its emails keep its
// state, expected date and tracking page up to date.
void applyAmazon(Store &store, const Mail::Notice &n, bool recent, const QSet<QString> &done) {
    using Mail::Notice;
    const QString order = n.orders.value(0);
    if (order.isEmpty() || n.kind == Notice::None)
        return;
    if (n.kind == Notice::Cancelled) {
        store.dropOrder(order);
        return;
    }
    int at = indexOfOrder(store.parcels(), order, false);
    if (at < 0) {
        if (!recent || done.contains(order) || store.wasRemoved(order, order))
            return;
        store.addOrder(order, n.name, "amazon");
        store.update(order, {{"untracked", true}}, false);
        at = indexOfOrder(store.parcels(), order, false);
    }
    const QJsonObject parcel = store.parcels()[at].toObject();
    const QString number = parcel.value("number").toString();
    if (parcel.value("archived").toBool())
        return;
    store.add(number, n.name, {}, {});
    // With the carrier's number added, Cainiao or a refresh tracks it.
    if (!parcel.value("untracked").toBool())
        return;
    QJsonObject fields;
    if (!n.eta.isEmpty())
        fields.insert("eta", n.eta);
    if (!n.link.isEmpty())
        fields.insert("link", n.link);
    if (n.kind == Notice::Shipped) {
        fields.insert("unshipped", QJsonValue::Null);
        fields.insert("status", n.status);
        fields.insert("summary", n.summary);
    }
    if (!fields.isEmpty())
        store.update(number, fields, n.kind == Notice::Shipped);
}

} // namespace

int Mail::apply(Store &store, QList<Notice> notices, const QDateTime &now, int days) {
    std::stable_sort(notices.begin(), notices.end(), [](const Notice &a, const Notice &b) { return a.when < b.when; });

    // What not to add: delivered or cancelled, as later emails tell.
    QSet<QString> done;
    for (const Notice &n : notices) {
        if ((n.kind == Notice::Package || n.kind == Notice::Shipped) && n.status == "delivered") {
            done.insert(n.number);
            for (const QString &order : n.orders)
                done.insert(order);
        }
        if (n.kind == Notice::Cancelled)
            for (const QString &order : n.orders)
                done.insert(order);
    }

    QMap<QString, QJsonObject> before;
    for (const auto &value : store.parcels())
        before.insert(value.toObject().value("number").toString(), value.toObject());

    for (const Notice &n : notices) {
        const bool recent = n.when.isValid() && n.when.daysTo(now) <= days;
        if (n.shop == "amazon") {
            applyAmazon(store, n, recent, done);
            continue;
        }
        switch (n.kind) {
        case Notice::None:
            break;
        case Notice::Ordered:
        case Notice::Shipped: {
            const QString order = n.orders.value(0);
            int at = indexOfOrder(store.parcels(), order, false);
            if (at < 0) {
                if (!recent || done.contains(order) || store.wasRemoved(order, order))
                    break;
                store.addOrder(order, n.name, n.shop.isEmpty() ? QStringLiteral("aliexpress") : n.shop);
                at = indexOfOrder(store.parcels(), order, false);
            }
            const QJsonObject parcel = store.parcels()[at].toObject();
            const QString number = parcel.value("number").toString();
            store.add(number, n.name, {}, {});
            if (!parcel.value("unshipped").toBool())
                break;
            if (!n.eta.isEmpty())
                store.update(number, {{"eta", n.eta}}, false);
            // Shipped, but its tracking number comes in a later "Package"
            // email: it waits as a shipped order without a number, which
            // that email (or T) replaces.
            if (n.kind == Notice::Shipped && !parcel.value("archived").toBool())
                store.update(number, {{"unshipped", QJsonValue::Null}, {"untracked", true},
                                      {"status", "transit"}, {"summary", "Shipped"}});
            break;
        }
        case Notice::Cancelled:
            for (const QString &order : n.orders)
                store.dropOrder(order);
            break;
        case Notice::Package: {
            bool removed = store.wasRemoved(n.number, {});
            for (const QString &order : n.orders)
                removed = removed || store.wasRemoved({}, order);
            if (removed)
                break;
            int at = store.indexOf(n.number);
            if (at >= 0 && store.parcels()[at].toObject().value("archived").toBool())
                break;
            if (at < 0) {
                // The order it ships waits under its order number: take its place.
                QString order = n.orders.value(0);
                for (const QString &o : n.orders)
                    if (indexOfOrder(store.parcels(), o, true) >= 0) {
                        order = o;
                        break;
                    }
                const bool waited = indexOfOrder(store.parcels(), order, true) >= 0;
                if (!waited && (!recent || done.contains(n.number)))
                    break;
                store.add(n.number, n.name, n.shop.isEmpty() ? QStringLiteral("aliexpress") : n.shop, order);
                at = store.indexOf(n.number);
            } else {
                // Listed under the order it has; the others join below.
                const bool ordered = !store.parcels()[at].toObject().value("order").toString().isEmpty();
                store.add(n.number, n.name, {}, ordered ? QString() : n.orders.value(0));
            }
            // The other orders in the same package wait no more: they are
            // listed as what is in it.
            QJsonArray items;
            QStringList listed;
            for (const Item &item : n.items) {
                items.append(QJsonObject{{"order", item.order}, {"name", item.name}, {"image", item.image}});
                listed << item.order;
            }
            for (const QString &o : n.orders)
                if (!listed.contains(o))
                    items.append(QJsonObject{{"order", o}});
            store.addItems(n.number, items);
            at = store.indexOf(n.number);
            const QJsonObject parcel = store.parcels()[at].toObject();
            // What only the email knows: the carrier, the date, the shop's
            // tracking page.
            QJsonObject known;
            if (!n.carrier.isEmpty() && parcel.value("carrier").toString().isEmpty())
                known.insert("carrier", n.carrier);
            if (!n.eta.isEmpty())
                known.insert("eta", n.eta);
            if (!n.link.isEmpty())
                known.insert("link", n.link);
            if (!known.isEmpty())
                store.update(n.number, known, false);
            // Real tracking (Cainiao's, iHerb's) is better than an email's
            // subject line.
            if (parcel.value("tracker").toString().isEmpty() && parcel.value("status").toString() != "delivered") {
                QJsonObject fields{{"status", n.status}};
                if (!n.summary.isEmpty())
                    fields.insert("summary", n.summary);
                store.update(n.number, fields);
            }
            break;
        }
        }
    }

    // The first picture an email shows stays the parcel's picture.
    for (const Notice &n : notices) {
        if (n.image.isEmpty())
            continue;
        int at = n.number.isEmpty() ? -1 : store.indexOf(n.number);
        for (const QString &order : n.orders)
            if (at < 0)
                at = indexOfOrder(store.parcels(), order, false);
        if (at >= 0 && store.parcels()[at].toObject().value("image").toString().isEmpty())
            store.update(store.parcels()[at].toObject().value("number").toString(), {{"image", n.image}}, false);
    }

    int changed = 0;
    for (const auto &value : store.parcels()) {
        const QJsonObject p = value.toObject();
        if (before.value(p.value("number").toString()) != p)
            ++changed;
    }
    return changed;
}

Gmail::Gmail(GoogleAuth *auth, const QString &apiBase, QObject *parent)
    : QObject(parent), m_auth(auth), m_base(apiBase) {}

QString Gmail::query(int days) {
    return QStringLiteral("from:(transaction@notice.aliexpress.com OR auto-confirm@amazon.com OR shipment-tracking@amazon.com"
                          " OR order-update@amazon.com OR payments-messages@amazon.com OR noreply@info.iherb.com OR noreply@iherb.com)"
                          " newer_than:%1d")
        .arg(days);
}

QUrl Gmail::listUrl(const QString &pageToken) const {
    if (!m_base.isEmpty())
        return QUrl(m_base + "/messages" + (pageToken.isEmpty() ? QString() : "-" + pageToken) + ".json");
    QUrl url("https://gmail.googleapis.com/gmail/v1/users/me/messages");
    QUrlQuery q;
    q.addQueryItem("q", query());
    // The trash and spam too: a filter may send these emails straight there.
    q.addQueryItem("includeSpamTrash", "true");
    q.addQueryItem("maxResults", "100");
    if (!pageToken.isEmpty())
        q.addQueryItem("pageToken", pageToken);
    url.setQuery(q);
    return url;
}

QUrl Gmail::messageUrl(const QString &id) const {
    if (!m_base.isEmpty())
        return QUrl(m_base + "/messages/" + id + ".json");
    return QUrl("https://gmail.googleapis.com/gmail/v1/users/me/messages/" + QUrl::toPercentEncoding(id) + "?format=full");
}

namespace {

QNetworkRequest request(const QUrl &url, const QString &token) {
    QNetworkRequest r(url);
    r.setRawHeader("Authorization", "Bearer " + token.toUtf8());
    r.setTransferTimeout(30000);
    return r;
}

QString errorOf(QNetworkReply *reply, const QJsonObject &answer) {
    const QString message = answer.value("error").toObject().value("message").toString();
    return message.isEmpty() ? reply->errorString() : message;
}

QString header(const QJsonObject &payload, const QString &name) {
    for (const auto &value : payload.value("headers").toArray())
        if (value.toObject().value("name").toString().compare(name, Qt::CaseInsensitive) == 0)
            return value.toObject().value("value").toString();
    return {};
}

// The HTML part, or failing that the plain one, of a message in format=full.
QString bodyOf(const QJsonObject &part, const QString &type) {
    if (part.value("mimeType").toString() == type) {
        const QByteArray data = part.value("body").toObject().value("data").toString().toLatin1();
        return QString::fromUtf8(QByteArray::fromBase64(data, QByteArray::Base64UrlEncoding));
    }
    for (const auto &child : part.value("parts").toArray())
        if (const QString body = bodyOf(child.toObject(), type); !body.isEmpty())
            return body;
    return {};
}

void readMessage(const QJsonObject &message, QString *subject, QString *html, QDateTime *when, QString *from) {
    const QJsonObject payload = message.value("payload").toObject();
    *subject = header(payload, "Subject");
    *from = header(payload, "From");
    *html = bodyOf(payload, "text/html");
    if (html->isEmpty())
        *html = bodyOf(payload, "text/plain");
    *when = QDateTime::fromMSecsSinceEpoch(message.value("internalDate").toString().toLongLong());
}

} // namespace

void Gmail::check(const QSet<QString> &seen) {
    if (m_busy)
        return;
    m_busy = true;
    m_seen = seen;
    m_listed.clear();
    m_todo.clear();
    m_read.clear();
    m_auth->withToken([this](const QString &token, const QString &error) {
        if (token.isEmpty())
            finish(error);
        else
            list(token, {});
    });
}

void Gmail::list(const QString &token, const QString &pageToken) {
    QNetworkReply *reply = m_network.get(request(listUrl(pageToken), token));
    connect(reply, &QNetworkReply::finished, this, [this, reply, token] {
        reply->deleteLater();
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError) {
            finish(errorOf(reply, answer));
            return;
        }
        for (const auto &value : answer.value("messages").toArray()) {
            const QString id = value.toObject().value("id").toString();
            m_listed << id;
            if (!m_seen.contains(id))
                m_todo << id;
        }
        const QString more = answer.value("nextPageToken").toString();
        if (!more.isEmpty() && m_listed.size() < 1000)
            list(token, more);
        else
            next(token);
    });
}

void Gmail::next(const QString &token) {
    if (m_todo.isEmpty()) {
        finish({});
        return;
    }
    const QString id = m_todo.takeFirst();
    QNetworkReply *reply = m_network.get(request(messageUrl(id), token));
    connect(reply, &QNetworkReply::finished, this, [this, reply, token] {
        reply->deleteLater();
        const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError) {
            finish(errorOf(reply, answer));
            return;
        }
        QString subject, html, from;
        QDateTime when;
        readMessage(answer, &subject, &html, &when, &from);
        m_read << Mail::read(subject, html, when, from);
        next(token);
    });
}

void Gmail::finish(const QString &error) {
    m_busy = false;
    // A failed check reads nothing as seen, so the next one tries again.
    if (!error.isEmpty())
        m_read.clear();
    emit checked(error.isEmpty() ? m_listed : QSet<QString>{}, m_read, error);
}

void Gmail::fetch(const QString &id) {
    m_auth->withToken([this, id](const QString &token, const QString &error) {
        if (token.isEmpty()) {
            emit fetched({}, {}, {}, error);
            return;
        }
        QNetworkReply *reply = m_network.get(request(messageUrl(id), token));
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            reply->deleteLater();
            const QJsonObject answer = QJsonDocument::fromJson(reply->readAll()).object();
            if (reply->error() != QNetworkReply::NoError) {
                emit fetched({}, {}, {}, errorOf(reply, answer));
                return;
            }
            QString subject, html, from;
            QDateTime when;
            readMessage(answer, &subject, &html, &when, &from);
            emit fetched(subject, html, from, {});
        });
    });
}
