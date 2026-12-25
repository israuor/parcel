#include <QDir>
#include <QImage>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <ctime>

#include "backend.h"
#include "cainiao.h"
#include "cli.h"
#include "google.h"
#include "iherb.h"
#include "mail.h"
#include "store.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

// A claude that records its arguments, says what it's doing in stream-json,
// and exits with the given code.
QString fakeClaude(const QString &directory, int exitCode) {
    const QString command = directory + "/claude";
    write(command, "#!/bin/bash\nprintf '%s\\n' \"$@\" > '" + directory.toUtf8() + "/args'\n"
                   "echo '{\"type\":\"assistant\",\"message\":{\"content\":[{\"type\":\"tool_use\",\"input\":{\"url\":\"https://www.aliexpress.com/p/order/index.html\"}}]}}'\n"
                   "echo '{\"type\":\"result\",\"result\":\"Updated 2 parcels.\"}'\n"
                   "exit " + QByteArray::number(exitCode) + "\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

// A Cainiao answer, made up, in the shape global.cainiao.com sends.
const QByteArray cainiaoPickup = R"({"success":true,"module":[{"mailNo":"LP1","status":"CLEAR_CUSTOMS","detailList":[
  {"timeStr":"2026-12-20 17:23:16","standerdDesc":"Carrier update","desc":"[IL,Haifa,North 3100000] Your package is now available for pickup at the designated location.","actionCode":"GSTA_INFORM_BUYER"},
  {"timeStr":"2026-12-19 14:42:09","standerdDesc":"Departed from customs","desc":"Leaving customs","actionCode":"CC_HO_OUT_SUCCESS"},
  {"timeStr":"2026-12-12 11:05:00","standerdDesc":"Accepted by carrier","desc":"","actionCode":"PICKUP"}]}]})";

// AliExpress emails, made up, in the shape they come: the subject says what
// happened, and the links carry the order.
const QString orderHtml = R"(<table><tr><td><a href="https://www.aliexpress.com/p/order/detail.html?orderId=%1&amp;tracelog=rowan">
  <img src="https://ae01.alicdn.com/logo.png" alt="AliExpress logo here"></a>
  <img src="https://ae01.alicdn.com/kf/item.jpg" alt=""></td><td><div><span>Original Roborock Dust Bag*3 ...</span></div></td></tr></table>)";
const QString packageHtml = R"(<a href="https://www.aliexpress.com/ssr/300002636/yzDkkRQK5D?businessCode=ug&amp;o_ids=%1&amp;edm_log_data=x">
  Your package has arrived</a><img alt="Honda Steering Wheel Emblem Badge, chrome">)";

// iHerb's emails and its tracking page's JSON, made up, in their shape.
const QString iherbConfirmed = R"(<td>Order Summary</td><td>Estimated arrival:</td><td>November 10 - November 17</td>
  <td>Order Details</td><td>California Gold Nutrition, Sport, Pure Creatine Monohydrate, Unflavored, 2.2 lbs (1 kg)</td>)";
const QString iherbShipped = R"(<td>Estimated arrival:</td><td>Feb 12 - Feb 19</td><td>Shipped via:</td><td>Exelot Locker &amp; Store Pickup</td>
  <a href="https://secure.iherb.com/tr/carrierTracking?orderNumber=%1-0&amp;trackingNumber=%2&amp;countryCode=IL&amp;utm_source=comms">Track Package</a>)";
const QByteArray iherbTracking = R"({"status":1,"isSuccess":true,"trackingProgress":{"currentStatus":"RP",
  "currentStep":{"StatusTimestamp":"2026-11-19T06:00:59","StatusCode":"RP","Location":{"City":"","Country":"Israel"},"Comments":"Package waiting for pickup by buyer"},
  "trackingHistory":[{"StatusTimestamp":"2026-11-11T14:32:00","StatusCode":"CC","Location":{"City":"","Country":"Israel"},"Comments":"Package released from customs"},
                     {"StatusTimestamp":"2026-11-06T18:13:35.044","StatusCode":"PU","Location":{"City":"Ontario","Country":"United States"},"Comments":null}]}})";

// One message as the Gmail API sends it in format=full.
QByteArray gmailMessage(const QString &id, const QString &subject, const QString &html, const QDateTime &when) {
    const QJsonObject payload{{"mimeType", "text/html"},
                              {"headers", QJsonArray{QJsonObject{{"name", "Subject"}, {"value", subject}}}},
                              {"body", QJsonObject{{"data", QString::fromLatin1(html.toUtf8().toBase64(QByteArray::Base64UrlEncoding))}}}};
    return QJsonDocument(QJsonObject{{"id", id}, {"internalDate", QString::number(when.toMSecsSinceEpoch())}, {"payload", payload}}).toJson();
}

// QTest::keyClicks only takes widgets; a QQuickWindow gets one key at a time.
void type(QWindow *window, const QString &text) {
    for (const QChar c : text)
        QTest::keyClick(window, c.toLatin1());
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class ParcelTests : public QObject {
    Q_OBJECT
    QTemporaryDir m_noSecret;

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        // Never the real keyring or Google client: no test reads real mail.
        qputenv("PARCEL_SECRET_FILE", m_noSecret.filePath("token").toUtf8());
        qputenv("PARCEL_GOOGLE_CLIENT", m_noSecret.filePath("client.json").toUtf8());
    }

    void mailReadsAliExpressEmails() {
        const QDateTime when = QDateTime::currentDateTime();
        Mail::Notice n = Mail::read("Order 8100000000000011: order confirmed", orderHtml.arg("8100000000000011"), when);
        QCOMPARE(n.kind, Mail::Notice::Ordered);
        QCOMPARE(n.orders, QStringList{"8100000000000011"});
        QCOMPARE(n.name, QString("Roborock Dust Bag"));

        n = Mail::read("Package DSVPH000000001: in your country/region", packageHtml.arg("8100000000000022%2C8100000000000033"), when);
        QCOMPARE(n.kind, Mail::Notice::Package);
        QCOMPARE(n.number, QString("DSVPH000000001"));
        QCOMPARE(n.orders, (QStringList{"8100000000000022", "8100000000000033"}));
        QCOMPARE(n.status, QString("transit"));
        QCOMPARE(n.summary, QString("In your country/region"));
        QCOMPARE(n.name, QString("Honda Steering Wheel Emblem Badge"));
        QCOMPARE(Mail::shortName("ABS Car Hood Front Bonnet Gri..."), QString("ABS Car Hood Front Bonnet"));
        QCOMPARE(Mail::shortName("1pcs 3D ABS high quality for cars..."), QString("3D ABS"));
        QCOMPARE(Mail::shortName("Hi Vis Reflective Safety T Shirt Men..."), QString("Hi Vis Reflective Safety T Shirt"));

        n = Mail::read("Package RS000000001IL is ready for pickup", packageHtml.arg("1"), when);
        QCOMPARE(n.status, QString("pickup"));
        QCOMPARE(n.summary, QString("Ready for pickup"));
        QCOMPARE(Mail::read("Package LP1 has an update", {}, when).summary, QString());

        QCOMPARE(Mail::read("Order 8100000000000044 has shipped", {}, when).kind, Mail::Notice::Shipped);
        QCOMPARE(Mail::read("Order 8100000000000044: order cancelled", {}, when).kind, Mail::Notice::Cancelled);
        QCOMPARE(Mail::read("Order 8100000000000055 has been finished", {}, when).kind, Mail::Notice::None);
        QCOMPARE(Mail::read("You have a message from a seller!", {}, when).kind, Mail::Notice::None);
        QCOMPARE(Mail::read("Your delayed delivery coupon code", {}, when).kind, Mail::Notice::None);
    }

    void mailAddsOrdersAndTrackingNumbers() {
        QTemporaryDir dir;
        Store store(dir.filePath("parcels.json"));
        const QDateTime now = QDateTime::currentDateTime();
        auto notice = [&](Mail::Notice::Kind kind, const QStringList &orders, const QString &number, int daysAgo,
                          const QString &status = "transit") {
            Mail::Notice n;
            n.kind = kind;
            n.orders = orders;
            n.number = number;
            n.status = status;
            n.name = "Item " + orders.value(0);
            n.when = now.addDays(-daysAgo);
            return n;
        };
        QVERIFY(store.add("OLD1", "Lamp", "aliexpress", "900"));
        QVERIFY(store.setArchived("OLD1", true));
        QVERIFY(store.addOrder("777", "Gone", "aliexpress"));
        QVERIFY(store.remove("777"));

        const int changed = Mail::apply(store, {
            // Out of order on purpose: apply sorts them by date.
            notice(Mail::Notice::Package, {"100", "101"}, "LP100", 2),
            notice(Mail::Notice::Ordered, {"100"}, {}, 5),
            notice(Mail::Notice::Ordered, {"101"}, {}, 5),
            notice(Mail::Notice::Ordered, {"200"}, {}, 1),
            notice(Mail::Notice::Ordered, {"300"}, {}, 40),           // too old to add
            notice(Mail::Notice::Ordered, {"777"}, {}, 1),            // removed by the user
            notice(Mail::Notice::Package, {"900"}, "OLD1", 1, "pickup"),  // archived
            notice(Mail::Notice::Ordered, {"400"}, {}, 3),
            notice(Mail::Notice::Cancelled, {"400"}, {}, 2),
            notice(Mail::Notice::Package, {"500"}, "LP500", 10, "delivered"),  // done before it was listed
        }, now);

        QStringList numbers;
        for (const auto &value : store.parcels())
            numbers << value.toObject().value("number").toString();
        QCOMPARE(numbers, (QStringList{"OLD1", "LP100", "200"}));
        QCOMPARE(changed, 2);
        const QJsonObject shipped = store.parcels()[store.indexOf("LP100")].toObject();
        QCOMPARE(shipped.value("order").toString(), QString("100"));
        QCOMPARE(shipped.value("name").toString(), QString("Item 100"));
        QCOMPARE(shipped.value("status").toString(), QString("transit"));
        QVERIFY(!shipped.contains("unshipped"));
        QVERIFY(store.parcels()[store.indexOf("200")].toObject().value("unshipped").toBool());
        QCOMPARE(store.parcels()[store.indexOf("OLD1")].toObject().value("status").toString(), QString("pending"));

        // Cainiao's tracking wins over what a later email's subject says.
        QVERIFY(store.update("LP100", {{"tracker", "cainiao"}, {"status", "pickup"}}));
        Mail::apply(store, {notice(Mail::Notice::Package, {"100"}, "LP100", 0, "transit")}, now);
        QCOMPARE(store.parcels()[store.indexOf("LP100")].toObject().value("status").toString(), QString("pickup"));
    }

    void mailReadsAmazonEmails() {
        // Made up, in the shape Amazon sends: the tracking page hides in a
        // redirect link, and no carrier tracking number appears anywhere.
        const QString shipped = R"(<div>Your package was shipped!</div><div>Arriving March 5</div>
          <div>Order #</div><div>&#x202b;111-0000001-1234567</div>
          <a href="https://www.amazon.com/gp/r.html?C=X&amp;U=https%3A%2F%2Fwww.amazon.com%2Fprogress-tracker%2Fpackage%3F_encoding%3DUTF8%26orderId%3D111-0000001-1234567%26packageIndex%3D0%26shipmentId%3DAbC123xYz%26ref_%3Dx">Track package</a>)";
        const QDateTime when = QDateTime::currentDateTime();
        Mail::Notice n = Mail::read("Shipped: \"5.11 Tactical Men's Apex...\"", shipped, when, "Amazon.com <shipment-tracking@amazon.com>");
        QCOMPARE(n.shop, QString("amazon"));
        QCOMPARE(n.kind, Mail::Notice::Shipped);
        QCOMPARE(n.orders, QStringList{"111-0000001-1234567"});
        QCOMPARE(n.name, QString("5.11 Tactical Men's Apex"));
        QCOMPARE(n.eta, QString("March 5"));
        QCOMPARE(n.status, QString("transit"));
        QCOMPARE(n.link, QString("https://www.amazon.com/progress-tracker/package?orderId=111-0000001-1234567&shipmentId=AbC123xYz&packageIndex=0"));

        n = Mail::read("Your Amazon.com order of \"FallTech Iron...\" and 2 more items.",
                       "<td>Your package will arrive by</td><td>Thursday, June 26</td><td>Order # 114-0000002-7654321</td>", when);
        QCOMPARE(n.kind, Mail::Notice::Ordered);
        QCOMPARE(n.eta, QString("Thursday, June 26"));
        QCOMPARE(n.orders, QStringList{"114-0000002-7654321"});
        QCOMPARE(Mail::read("Your Amazon.com order of 2x \"Klein Tools...\" has shipped!", "114-0000002-7654321", when).kind,
                 Mail::Notice::Shipped);
        QCOMPARE(Mail::read("Refund on order 111-0000003-1111111", {}, when, "payments-messages@amazon.com").kind,
                 Mail::Notice::Cancelled);
        QCOMPARE(Mail::read("amazon.com: Sign-in", {}, when, "account-update@amazon.com").kind, Mail::Notice::None);
    }

    void aPackagesNewNumberJoinsItsEntry() {
        // Cainiao names the number a package travels under now.
        QByteArray old = cainiaoPickup;
        old.replace(R"("mailNo":"LP1",)", R"("mailNo":"AP00000000000001","realMailNo":"Latest Tracking Number:\tDSVPH000000002","copyRealMailNo":"DSVPH000000002",)");
        QCOMPARE(Cainiao::parse(old).latest, QString("DSVPH000000002"));
        QCOMPARE(Cainiao::parse(cainiaoPickup).latest, QString());
        QByteArray same = cainiaoPickup;
        same.replace(R"("mailNo":"LP1",)", R"("mailNo":"LP1","copyRealMailNo":"LP1",)");
        QCOMPARE(Cainiao::parse(same).latest, QString());

        // Both numbers came by email: two entries for one package, until an
        // update hears from Cainiao that the first one became the second.
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("cainiao"));
        QVERIFY(write(dir.filePath("cainiao/AP00000000000001.json"), old));
        QByteArray newer = cainiaoPickup;
        newer.replace(R"("mailNo":"LP1",)", R"("mailNo":"DSVPH000000002",)");
        QVERIFY(write(dir.filePath("cainiao/DSVPH000000002.json"), newer));
        const QString path = dir.filePath("parcels.json");
        {
            Store store(path);
            QVERIFY(store.add("AP00000000000001", "Silicone case", "aliexpress", "8100000000000011"));
            QVERIFY(store.update("AP00000000000001", {{"image", "https://ae-pic-a1.aliexpress-media.com/kf/Scase.jpg_220x220.jpg"}}, false));
            QVERIFY(store.addItems("AP00000000000001", QJsonArray{QJsonObject{{"order", "8100000000000011"}, {"name", "Silicone case"}},
                                                                  QJsonObject{{"order", "8100000000000022"}, {"name", "Car emblem"}}}));
            QVERIFY(store.add("DSVPH000000002", "Silicone case cover", "aliexpress", "8100000000000011"));
            QVERIFY(store.save());
        }
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"), QUrl::fromLocalFile(dir.filePath("cainiao")).toString());
        QCOMPARE(backend.parcels().size(), 2);
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));
        QCOMPARE(backend.parcels().size(), 1);
        const QVariantMap parcel = backend.parcels().first().toMap();
        QCOMPARE(parcel.value("number").toString(), QString("DSVPH000000002"));
        QCOMPARE(parcel.value("formerNumbers").toStringList(), QStringList{"AP00000000000001"});
        // The first entry's name, picture and items stay; tracking goes on.
        QCOMPARE(parcel.value("name").toString(), QString("Silicone case"));
        QVERIFY(parcel.value("image").toString().endsWith("Scase.jpg_220x220.jpg"));
        QCOMPARE(parcel.value("items").toList().size(), 2);
        QCOMPARE(parcel.value("status").toString(), QString("pickup"));

        // The new number's history starts later: the earlier events stay.
        QByteArray later = cainiaoPickup;
        later.replace(R"("mailNo":"LP1",)", R"("mailNo":"DSVPH000000002",)");
        later.replace(R"(,
  {"timeStr":"2026-12-12 11:05:00","standerdDesc":"Accepted by carrier","desc":"","actionCode":"PICKUP"})", "");
        QVERIFY(later.size() < newer.size());
        QVERIFY(write(dir.filePath("cainiao/DSVPH000000002.json"), later));
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        const QVariantList events = backend.parcels().first().toMap().value("events").toList();
        QCOMPARE(events.size(), 3);
        QCOMPARE(events.last().toMap().value("text").toString(), QString("Accepted by carrier"));

        Store store(path);
        QVERIFY(store.load());
        // An email or a refresh about the old number finds the same entry.
        QCOMPARE(store.indexOf("AP00000000000001"), 0);
        QVERIFY(store.add("AP00000000000001", {}, "aliexpress", "8100000000000011"));
        QCOMPARE(store.parcels().size(), 1);
        Mail::Notice n;
        n.kind = Mail::Notice::Package;
        n.shop = "aliexpress";
        n.number = "AP00000000000001";
        n.orders = {"8100000000000011"};
        n.when = QDateTime::currentDateTime();
        Mail::apply(store, {n}, QDateTime::currentDateTime());
        QCOMPARE(store.parcels().size(), 1);
        QCOMPARE(store.parcels()[0].toObject().value("number").toString(), QString("DSVPH000000002"));

        // Removing it remembers both numbers.
        QVERIFY(store.remove("DSVPH000000002"));
        QVERIFY(store.wasRemoved("AP00000000000001", {}));
        QVERIFY(store.wasRemoved("DSVPH000000002", {}));

        // Renumbered alone, without a twin, it simply takes the new number.
        Store single(dir.filePath("single.json"));
        QVERIFY(single.add("LP00000000001", "Lamp", "aliexpress", {}));
        QVERIFY(single.renumber("LP00000000001", "lp00000000002"));
        QCOMPARE(single.parcels()[0].toObject().value("number").toString(), QString("LP00000000002"));
        QVERIFY(!single.renumber("LP00000000002", "LP00000000002"));
        QVERIFY(!single.renumber("NOPE", "LP00000000003"));
    }

    void aliexpressShippedOrdersWaitForTheirNumber() {
        QTemporaryDir dir;
        Store store(dir.filePath("parcels.json"));
        const QDateTime now = QDateTime::currentDateTime();
        auto notice = [&](Mail::Notice::Kind kind, const QString &number, int minutes) {
            Mail::Notice n;
            n.kind = kind;
            n.shop = "aliexpress";
            n.orders = {"8100000000000011"};
            n.number = number;
            n.name = "Car emblem";
            n.when = now.addSecs(minutes * 60);
            return n;
        };
        Mail::apply(store, {notice(Mail::Notice::Ordered, {}, -60), notice(Mail::Notice::Shipped, {}, -30)}, now);
        QCOMPARE(store.parcels().size(), 1);
        QJsonObject parcel = store.parcels()[0].toObject();
        QCOMPARE(parcel.value("number").toString(), QString("8100000000000011"));
        QVERIFY(!parcel.contains("unshipped"));
        QVERIFY(parcel.value("untracked").toBool());
        QCOMPARE(parcel.value("status").toString(), QString("transit"));
        QCOMPARE(parcel.value("summary").toString(), QString("Shipped"));

        // Read again (an older Parcel's emails are), it stays as it is.
        Mail::apply(store, {notice(Mail::Notice::Ordered, {}, -60), notice(Mail::Notice::Shipped, {}, -30)}, now);
        QCOMPARE(store.parcels().size(), 1);
        QVERIFY(store.parcels()[0].toObject().value("untracked").toBool());

        // The "Package" email's number takes the order's place.
        Mail::Notice package = notice(Mail::Notice::Package, "LP00000000001", -10);
        package.status = "transit";
        Mail::apply(store, {package}, now);
        QCOMPARE(store.parcels().size(), 1);
        parcel = store.parcels()[0].toObject();
        QCOMPARE(parcel.value("number").toString(), QString("LP00000000001"));
        QCOMPARE(parcel.value("order").toString(), QString("8100000000000011"));
        QVERIFY(!parcel.contains("untracked"));
        QVERIFY(!parcel.contains("summary"));

        // A shipped order AliExpress then cancels goes, like a waiting one.
        Store other(dir.filePath("other.json"));
        Mail::apply(other, {notice(Mail::Notice::Shipped, {}, -30)}, now);
        QCOMPARE(other.parcels().size(), 1);
        QVERIFY(other.parcels()[0].toObject().value("untracked").toBool());
        Mail::apply(other, {notice(Mail::Notice::Cancelled, {}, -5)}, now);
        QCOMPARE(other.parcels().size(), 0);
    }

    void ordersInOnePackageAreAllListed() {
        QTemporaryDir dir;
        const QString path = dir.filePath("parcels.json");
        Store store(path);
        const QDateTime now = QDateTime::currentDateTime();
        const QString link = "<a href=\"https://www.aliexpress.com/ssr/1/x?a=b&amp;o_ids=%1&amp;edm_log_data=x\">";
        const QString server = "https://ae-pic-a1.aliexpress-media.com/kf/";
        auto listed = [&](const QString &order, const QString &picture, const QString &title) {
            return link.arg(order) + "<img src=\"" + server + picture + ".jpg\"></a><span>\n  " + title + "\n </span><img src=\"" + server + "Sicon/54x54.png\">";
        };
        const QString html = link.arg("8100000000000011") + "Track packages</a>" + listed("8100000000000011", "Sone", "Phone Cover Protective For ...")
                             + listed("8100000000000022", "Stwo", "Car Wheel Badge ...") + listed("8100000000000033", "Sthree", "Desk Lamp Shade ...")
                             // Not ordered: it has no order of its own.
                             + "<img src=\"" + server + "Sad.jpg\"><span>You may also like this ...</span>";
        const Mail::Notice package = Mail::read("Package AP00000000000001 has an update", html, now.addSecs(-60));
        QCOMPARE(package.items.size(), 3);
        QCOMPARE(package.items[1].order, QString("8100000000000022"));
        QCOMPARE(package.items[1].name, QString("Car Wheel Badge"));
        QCOMPARE(package.items[1].image, server + "Stwo.jpg_220x220.jpg");

        QVERIFY(store.addOrder("8100000000000011", "Phone cover", "aliexpress"));
        QVERIFY(store.addOrder("8100000000000022", "My badge", "aliexpress"));
        QVERIFY(store.addOrder("8100000000000099", "Elsewhere", "aliexpress"));
        // Read twice, it says the same.
        for (int i = 0; i < 2; ++i) {
            Mail::apply(store, {package}, now);
            QCOMPARE(store.parcels().size(), 2);
            const QJsonObject parcel = store.parcels()[store.indexOf("AP00000000000001")].toObject();
            QCOMPARE(parcel.value("order").toString(), QString("8100000000000011"));
            QCOMPARE(parcel.value("name").toString(), QString("Phone cover"));
            const QJsonArray items = parcel.value("items").toArray();
            QCOMPARE(items.size(), 3);
            QCOMPARE(items[0].toObject().value("name").toString(), QString("Phone cover"));
            QCOMPARE(items[1].toObject().value("name").toString(), QString("My badge"));
            QCOMPARE(items[1].toObject().value("image").toString(), server + "Stwo.jpg_220x220.jpg");
            QCOMPARE(items[2].toObject().value("name").toString(), QString("Desk Lamp Shade"));
        }

        // A late email about one of the others, or a refresh, doesn't bring it back.
        Mail::apply(store, {Mail::read("Order 8100000000000022: order shipped", {}, now)}, now);
        QVERIFY(store.addOrder("8100000000000033", "Lamp", "aliexpress"));
        QCOMPARE(store.parcels().size(), 2);

        // A refresh that finds another order under the same number adds it.
        QVERIFY(store.add("AP00000000000001", "Late one", "aliexpress", "8100000000000099"));
        QCOMPARE(store.parcels().size(), 1);
        QJsonObject parcel = store.parcels()[0].toObject();
        QCOMPARE(parcel.value("order").toString(), QString("8100000000000011"));
        QCOMPARE(parcel.value("items").toArray().size(), 4);
        QCOMPARE(parcel.value("items").toArray()[3].toObject().value("name").toString(), QString("Elsewhere"));

        // Removed, none of its orders comes back.
        QVERIFY(store.remove("AP00000000000001"));
        for (const QString order : {"8100000000000011", "8100000000000022", "8100000000000033", "8100000000000099"})
            QVERIFY(store.wasRemoved({}, order));
        Mail::apply(store, {package}, now);
        QCOMPARE(store.parcels().size(), 0);
        store.forget("AP00000000000001");
        QVERIFY(store.removed().isEmpty());
    }

    void mailFindsTheItemsPicture() {
        // Made-up addresses in each shop's shape: banners and icons first,
        // then the ordered item, then "you may also like" items.
        const QString aliexpress = "<img src=\"https://ae-pic-a1.aliexpress-media.com/kf/Sbanner1T.png\">"
                                 "<img src=\"https://ae-pic-a1.aliexpress-media.com/kf/Sicon/54x54.png\">"
                                 "<img src=\"https://ae-pic-a1.aliexpress-media.com/kf/Sitem2W.png\"><div><span>3D ABS Car Fender Emblem ...</span></div>" "<img src=\"https://ae-pic-a1.aliexpress-media.com/kf/Sother3.jpg\">";
        QCOMPARE(Mail::imageIn(aliexpress, "aliexpress"), QString("https://ae-pic-a1.aliexpress-media.com/kf/Sitem2W.png_220x220.jpg"));
        const QString amazon = "<img src=\"https://m.media-amazon.com/images/G/01/outbound/etc/steptracker-checkmark._CB55_.png\">"
                                 "<img src=\"https://m.media-amazon.com/images/I/71abcDEF12L._SS90_.jpg\" alt=\"Cargo pants\">"
                                 "<img src=\"https://m.media-amazon.com/images/I/51zzzZZZ99L._SR276,276_.jpg\" alt=\"Belt\">";
        QCOMPARE(Mail::imageIn(amazon, "amazon"), QString("https://m.media-amazon.com/images/I/71abcDEF12L._SL300_.jpg"));
        const QString iherb = "<img src=\"https://s3.images-iherb.com/static/i/myaccount/emails/iherb-header-v2.png\">"
                                 "<img src=\"https://s3.images-iherb.com/cgn/cgn00001/m/12.jpg\"><img src=\"https://s3.images-iherb.com/drb/drb00002/l/34.jpg\">";
        QCOMPARE(Mail::imageIn(iherb, "iherb"), QString("https://s3.images-iherb.com/cgn/cgn00001/m/12.jpg"));
        QCOMPARE(Mail::imageIn("<p>No pictures</p>", "aliexpress"), QString());
        QCOMPARE(Mail::read("Order 8100000000000011: order confirmed", aliexpress, QDateTime::currentDateTime()).image,
                 QString("https://ae-pic-a1.aliexpress-media.com/kf/Sitem2W.png_220x220.jpg"));
    }

    void parcelsShowTheirItemsPicture() {
        QTemporaryDir dir;
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(dir.filePath("item.png")));
        QVERIFY(write(dir.filePath("broken.png"), "not a picture"));
        const QString path = dir.filePath("parcels.json");
        {
            Store store(path);
            QVERIFY(store.add("LP1", "Lamp", "aliexpress", {}));
            QVERIFY(store.add("LP2", "Desk", "aliexpress", {}));
            QVERIFY(store.add("LP3", "Chair", "aliexpress", {}));
            QVERIFY(store.update("LP1", {{"image", QUrl::fromLocalFile(dir.filePath("item.png")).toString()}}, false));
            QVERIFY(store.update("LP2", {{"image", QUrl::fromLocalFile(dir.filePath("broken.png")).toString()}}, false));
            // Only the shops' image servers: this one isn't fetched.
            QVERIFY(store.update("LP3", {{"image", "https://tracker.example.com/open.png"}}, false));
            QVERIFY(store.save());
            // The first picture stays: a later email doesn't replace it.
            Mail::Notice n;
            n.kind = Mail::Notice::Ordered;
            n.shop = "aliexpress";
            n.orders = {"LP1"};
            n.image = "https://ae-pic-a1.aliexpress-media.com/kf/Sother.jpg_220x220.jpg";
            QVERIFY(store.load());
            QVERIFY(store.add("LP1", {}, {}, "LP1"));
            Mail::apply(store, {n}, QDateTime::currentDateTime());
            QVERIFY(store.parcels()[store.indexOf("LP1")].toObject().value("image").toString().endsWith("item.png"));
        }

        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"));
        auto parcel = [&](const QString &number) {
            for (const auto &p : backend.parcels())
                if (p.toMap().value("number") == number)
                    return p.toMap();
            return QVariantMap();
        };
        QTRY_VERIFY(!parcel("LP1").value("imageFile").toString().isEmpty());
        const QString file = QUrl(parcel("LP1").value("imageFile").toString()).toLocalFile();
        QVERIFY(QFile::exists(file));
        QVERIFY(QFileInfo(file).absolutePath() == dir.filePath("images"));
        QVERIFY(!parcel("LP2").contains("imageFile"));
        QVERIFY(!parcel("LP3").contains("imageFile"));

        // A removed parcel's picture goes at the next start.
        backend.remove("LP1");
        Backend restarted(path, dir.filePath("claude"), dir.filePath("parcel"));
        QVERIFY(!QFile::exists(file));
    }

    void mailReadsIHerbEmails() {
        const QDateTime when = QDateTime::currentDateTime();
        Mail::Notice n = Mail::read("Order Confirmed #500000001", iherbConfirmed, when, "iHerb <noreply@info.iherb.com>");
        QCOMPARE(n.shop, QString("iherb"));
        QCOMPARE(n.kind, Mail::Notice::Ordered);
        QCOMPARE(n.orders, QStringList{"500000001"});
        QCOMPARE(n.name, QString("Pure Creatine Monohydrate"));
        QCOMPARE(n.eta, QString("November 10 - November 17"));

        n = Mail::read("Order Shipped #500000001", iherbShipped.arg("500000001", "XLT000000001"), when, "noreply@info.iherb.com");
        QCOMPARE(n.kind, Mail::Notice::Package);
        QCOMPARE(n.number, QString("XLT000000001"));
        QCOMPARE(n.carrier, QString("Exelot Locker & Store Pickup"));
        QCOMPARE(n.eta, QString("Feb 12 - Feb 19"));
        QCOMPARE(n.link, QString("https://secure.iherb.com/tr/carrierTracking?orderNumber=500000001-0&trackingNumber=XLT000000001&countryCode=IL"));
        QCOMPARE(IHerb::url(QUrl(n.link)).toString(),
                 QString("https://secure.iherb.com/tr/carrierTracking/TrApi/GetTrackingInfo/orderNumber=500000001-0&trackingNumber=XLT000000001&countryCode=IL"));

        n = Mail::read("Update on Your Order #500000001-0",
                       "<p>Your recent order has been delivered to the pick-up location and is awaiting pickup.</p>" + iherbShipped.arg("500000001", "XLT000000001"),
                       when, "noreply@info.iherb.com");
        QCOMPARE(n.orders, QStringList{"500000001"});
        QCOMPARE(n.status, QString("pickup"));
        QCOMPARE(Mail::read("Your Recent Order #500000002 Has Been Delayed", {}, when, "noreply@info.iherb.com").kind, Mail::Notice::None);
        QCOMPARE(Mail::read("How was your iHerb experience?", {}, when, "noreply@info.iherb.com").kind, Mail::Notice::None);

        const Cainiao::Result tracking = IHerb::parse(iherbTracking);
        QVERIFY(tracking.valid && tracking.found);
        QCOMPARE(tracking.fields.value("status").toString(), QString("pickup"));
        QCOMPARE(tracking.fields.value("tracker").toString(), QString("iherb"));
        const QJsonArray events = tracking.fields.value("events").toArray();
        QCOMPARE(events.size(), 3);
        QCOMPARE(events[0].toObject().value("time").toString(), QString("2026-11-19 06:00"));
        QCOMPARE(events[2].toObject().value("text").toString(), QString("Picked up by the carrier"));
        QCOMPARE(events[2].toObject().value("place").toString(), QString("Ontario"));
        QVERIFY(!IHerb::parse(R"({"isSuccess":false})").valid);
    }

    void iherbParcelsAreTrackedThroughIHerb() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("tracking"));
        QVERIFY(write(dir.filePath("tracking/iherb-XLT000000001.json"), iherbTracking));
        const QString path = dir.filePath("parcels.json");
        {
            Store store(path);
            const QDateTime now = QDateTime::currentDateTime();
            Mail::apply(store, {Mail::read("Order Confirmed #500000001", iherbConfirmed, now.addDays(-3), "noreply@info.iherb.com"),
                                Mail::read("Order Shipped #500000001", iherbShipped.arg("500000001", "XLT000000001"), now.addDays(-1),
                                           "noreply@info.iherb.com")}, now);
            QCOMPARE(store.parcels().size(), 1);
            const QJsonObject parcel = store.parcels()[0].toObject();
            QCOMPARE(parcel.value("number").toString(), QString("XLT000000001"));
            QCOMPARE(parcel.value("source").toString(), QString("iherb"));
            QCOMPARE(parcel.value("name").toString(), QString("Pure Creatine Monohydrate"));
            QCOMPARE(parcel.value("carrier").toString(), QString("Exelot Locker & Store Pickup"));
            QCOMPARE(parcel.value("eta").toString(), QString("Feb 12 - Feb 19"));
            QVERIFY(parcel.value("link").toString().contains("carrierTracking"));
            QVERIFY(store.save());
        }
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"), QUrl::fromLocalFile(dir.filePath("tracking")).toString());
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));
        const QVariantMap parcel = backend.parcels().first().toMap();
        QCOMPARE(parcel.value("status").toString(), QString("pickup"));
        QCOMPARE(parcel.value("tracker").toString(), QString("iherb"));
        QCOMPARE(parcel.value("summary").toString(), QString("Package waiting for pickup by buyer"));
    }

    void amazonOrdersWaitForTheirTrackingNumber() {
        QTemporaryDir dir;
        const QString path = dir.filePath("parcels.json");
        const QDateTime now = QDateTime::currentDateTime();
        auto notice = [&](Mail::Notice::Kind kind, const QString &order, const QString &eta, int daysAgo) {
            Mail::Notice n;
            n.shop = "amazon";
            n.kind = kind;
            n.orders = {order};
            n.name = "Cargo pants";
            n.eta = eta;
            n.when = now.addDays(-daysAgo);
            if (kind == Mail::Notice::Shipped) {
                n.status = "transit";
                n.summary = "Shipped";
                n.link = "https://www.amazon.com/progress-tracker/package?orderId=" + order;
            }
            return n;
        };
        {
            Store store(path);
            Mail::apply(store, {notice(Mail::Notice::Ordered, "111-1", "March 9", 3), notice(Mail::Notice::Ordered, "111-2", {}, 3),
                                notice(Mail::Notice::Cancelled, "111-2", {}, 2)}, now);
            QCOMPARE(store.parcels().size(), 1);
            QJsonObject order = store.parcels()[0].toObject();
            QCOMPARE(order.value("source").toString(), QString("amazon"));
            QVERIFY(order.value("unshipped").toBool());
            QVERIFY(order.value("untracked").toBool());
            QCOMPARE(order.value("eta").toString(), QString("March 9"));

            Mail::apply(store, {notice(Mail::Notice::Shipped, "111-1", "March 5", 1)}, now);
            order = store.parcels()[0].toObject();
            QVERIFY(!order.contains("unshipped"));
            QVERIFY(order.value("untracked").toBool());
            QCOMPARE(order.value("status").toString(), QString("transit"));
            QCOMPARE(order.value("eta").toString(), QString("March 5"));
            QVERIFY(order.value("link").toString().contains("111-1"));
            QVERIFY(store.save());
        }

        // The user adds the carrier's number for the order: no second entry.
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"));
        QVERIFY(backend.add("1Z999AA10123456784", "", "111-1"));
        QCOMPARE(backend.parcels().size(), 1);
        const QVariantMap tracked = backend.parcels().first().toMap();
        QCOMPARE(tracked.value("number").toString(), QString("1Z999AA10123456784"));
        QCOMPARE(tracked.value("order").toString(), QString("111-1"));
        QCOMPARE(tracked.value("name").toString(), QString("Cargo pants"));
        QCOMPARE(tracked.value("eta").toString(), QString("March 5"));
        QVERIFY(!tracked.contains("untracked"));
        QVERIFY(!tracked.contains("link"));

        // Later emails about the order leave the tracked parcel alone.
        Store store(path);
        QVERIFY(store.load());
        QVERIFY(store.update("1Z999AA10123456784", {{"status", "pickup"}}));
        Mail::apply(store, {notice(Mail::Notice::Shipped, "111-1", "March 6", 0)}, now);
        QCOMPARE(store.parcels().size(), 1);
        QCOMPARE(store.parcels()[0].toObject().value("status").toString(), QString("pickup"));
    }

    void updateReadsGmailThenCainiao() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("gmail/messages"));
        QVERIFY(QDir(dir.path()).mkpath("cainiao"));
        QVERIFY(write(dir.filePath("cainiao/LP00001.json"), cainiaoPickup));
        const QDateTime when = QDateTime::currentDateTime().addDays(-1);
        QVERIFY(write(dir.filePath("gmail/messages.json"), R"({"messages":[{"id":"m2"},{"id":"m1"}]})"));
        QVERIFY(write(dir.filePath("gmail/messages/m1.json"),
                      gmailMessage("m1", "Order 8100000000000011: order confirmed", orderHtml.arg("8100000000000011"), when)));
        QVERIFY(write(dir.filePath("gmail/messages/m2.json"),
                      gmailMessage("m2", "Package LP00001: left the departure region", packageHtml.arg("8100000000000011"), when.addSecs(60))));

        Backend backend(dir.filePath("parcels.json"), dir.filePath("claude"), dir.filePath("parcel"),
                        QUrl::fromLocalFile(dir.filePath("cainiao")).toString(), QUrl::fromLocalFile(dir.filePath("gmail")).toString());
        QVERIFY(!backend.mailConnected());
        backend.google().setAccessToken("token", QDateTime::currentDateTime().addSecs(3600));
        QVERIFY(backend.mailConnected());

        backend.updateTracking();
        QVERIFY(backend.updating());
        QTRY_VERIFY(!backend.updating());
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));
        QCOMPARE(backend.parcels().size(), 1);
        const QVariantMap parcel = backend.parcels().first().toMap();
        QCOMPARE(parcel.value("number").toString(), QString("LP00001"));
        QCOMPARE(parcel.value("order").toString(), QString("8100000000000011"));
        QCOMPARE(parcel.value("name").toString(), QString("Roborock Dust Bag"));
        // Then Cainiao, which knows the number by now.
        QCOMPARE(parcel.value("status").toString(), QString("pickup"));
        QCOMPARE(parcel.value("tracker").toString(), QString("cainiao"));
        QVERIFY(!backend.lastRefresh().isEmpty());

        // Read emails aren't fetched again.
        QVERIFY(QFile::remove(dir.filePath("gmail/messages/m1.json")));
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QVERIFY2(backend.error().isEmpty(), qPrintable(backend.error()));

        // A failed check says so, and Cainiao still runs.
        QVERIFY(QFile::remove(dir.filePath("gmail/messages.json")));
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QVERIFY(backend.error().contains("Gmail"));
    }

    void refreshCantTouchTheGmailConnection() {
        QTemporaryDir dir;
        qputenv("PARCEL_DATA", dir.filePath("parcels.json").toUtf8());
        qputenv("PARCEL_REFRESH", "1");
        QString out, err;
        QTextStream o(&out), e(&err);
        QCOMPARE(Cli::run({"mail", "disconnect"}, o, e), 1);
        qunsetenv("PARCEL_REFRESH");
        e.flush();
        QVERIFY(err.contains("refresh"));
        QCOMPARE(Cli::run({"mail", "status"}, o, e), 0);
        o.flush();
        QVERIFY(out.contains("isn't connected"));
    }

    void storeAddsUpdatesAndRemoves() {
        QTemporaryDir dir;
        const QString path = dir.filePath("sub/parcels.json");
        {
            Store store(path);
            QVERIFY(store.load());
            QVERIFY(store.add(" lp 0012 3456cn ", "Phone case", "manual", {}));
            QVERIFY(!store.add("  ", "Nothing", "manual", {}));
            QVERIFY(store.update("LP00123456CN", {{"status", "transit"}, {"number", "changed"}}));
            QVERIFY(!store.update("NOPE", {{"status", "transit"}}));
            QVERIFY(store.save());
        }
        Store store(path);
        QVERIFY(store.load());
        QCOMPARE(store.parcels().size(), 1);
        const QJsonObject parcel = store.parcels().first().toObject();
        QCOMPARE(parcel.value("number").toString(), QString("LP00123456CN"));
        QCOMPARE(parcel.value("status").toString(), QString("transit"));
        QVERIFY(!parcel.value("updated").toString().isEmpty());

        // A name the user typed wins over one a shop suggests later.
        QVERIFY(store.add("LP00123456CN", "Shop name", "aliexpress", "8123"));
        QCOMPARE(store.parcels().first().toObject().value("name").toString(), QString("Phone case"));
        QCOMPARE(store.parcels().first().toObject().value("order").toString(), QString("8123"));
        QVERIFY(store.remove("lp00123456cn"));
        QVERIFY(store.parcels().isEmpty());
    }

    void archiveKeepsParcelsOutOfTheMainView() {
        QTemporaryDir dir;
        const QString path = dir.filePath("parcels.json");
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"));
        QVERIFY(backend.add("AAA", "Lamp"));
        QVERIFY(backend.add("BBB", "Desk"));
        Store before(path);
        QVERIFY(before.load());
        const QString updated = before.parcels().first().toObject().value("updated").toString();

        backend.archive("AAA", true);
        QCOMPARE(backend.parcels().size(), 1);
        QCOMPARE(backend.archived().size(), 1);
        QCOMPARE(backend.archived().first().toMap().value("number").toString(), QString("AAA"));
        // Archiving isn't tracking news.
        Store after(path);
        QVERIFY(after.load());
        QCOMPARE(after.parcels().first().toObject().value("updated").toString(), updated);

        backend.archive("AAA", false);
        QCOMPARE(backend.parcels().size(), 2);
        QVERIFY(backend.archived().isEmpty());

        // Adding an archived number again brings it back.
        backend.archive("BBB", true);
        QVERIFY(backend.add("bbb", ""));
        QCOMPARE(backend.parcels().size(), 2);
        QVERIFY(backend.archived().isEmpty());
    }

    void cainiaoReadsTracking() {
        const Cainiao::Result pickup = Cainiao::parse(cainiaoPickup);
        QVERIFY(pickup.valid && pickup.found);
        QCOMPARE(pickup.fields.value("status").toString(), QString("pickup"));
        QCOMPARE(pickup.fields.value("summary").toString(),
                 QString("Your package is now available for pickup at the designated location."));
        const QJsonArray events = pickup.fields.value("events").toArray();
        QCOMPARE(events.size(), 3);
        QCOMPARE(events[0].toObject().value("place").toString(), QString("Haifa"));
        QCOMPARE(events[0].toObject().value("time").toString(), QString("2026-12-20 17:23"));
        QCOMPARE(events[1].toObject().value("text").toString(), QString("Departed from customs"));
        QCOMPARE(pickup.fields.value("tracker").toString(), QString("cainiao"));

        const Cainiao::Result delivered = Cainiao::parse(
            R"({"success":true,"module":[{"status":"DELIVERED","detailList":[{"timeStr":"2026-11-15 18:18:56","standerdDesc":"Package delivered","actionCode":"GTMS_SIGNED"}]}]})");
        QCOMPARE(delivered.fields.value("status").toString(), QString("delivered"));
        const Cainiao::Result moving = Cainiao::parse(
            R"({"success":true,"module":[{"status":"CLEAR_CUSTOMS","detailList":[{"timeStr":"2026-12-20 14:42:09","standerdDesc":"Departed from customs","actionCode":"CC_HO_OUT_SUCCESS"}]}]})");
        QCOMPARE(moving.fields.value("status").toString(), QString("transit"));

        // Unknown numbers, and answers of another shape, say so.
        const Cainiao::Result unknown = Cainiao::parse(R"({"success":true,"module":[{"mailNo":"X","detailList":[]}]})");
        QVERIFY(unknown.valid && !unknown.found);
        QVERIFY(!Cainiao::parse("<html>captcha</html>").valid);
        QVERIFY(!Cainiao::parse(R"({"success":false})").valid);
        QVERIFY(Cainiao::url("LP 1").toString().startsWith("https://global.cainiao.com/global/detail.json?mailNos=LP"));
    }

    // Cainiao's clock is the place's own: events in China were shown hours
    // ahead of the reader's time.
    void cainiaoTimesAreLocal() {
        const bool had = qEnvironmentVariableIsSet("TZ");
        const QByteArray before = qgetenv("TZ");
        const auto restore = qScopeGuard([&] {
            if (had)
                qputenv("TZ", before);
            else
                qunsetenv("TZ");
            tzset();
        });
        qputenv("TZ", "Asia/Jerusalem");
        tzset();
        const QJsonArray events = Cainiao::parse(
            R"({"success":true,"module":[{"status":"DELIVERING","detailList":[
              {"time":1766286000000,"timeStr":"2025-12-21 11:00:00","timeZone":"GMT+2","standerdDesc":"Arrived at customs"},
              {"time":1766260800000,"timeStr":"2025-12-21 04:00:00","timeZone":"GMT+8","standerdDesc":"Departed from warehouse"},
              {"time":1766257200000,"timeStr":"2025-12-21 03:00:00","timeZone":"GMT+0800","standerdDesc":"Package ready"},
              {"time":1766253600000,"timeStr":"2025-12-21 02:00:00","timeZone":"","standerdDesc":"Carrier note"},
              {"timeStr":"2025-12-20 09:30:00","standerdDesc":"Accepted by carrier"}]}]})").fields.value("events").toArray();
        QStringList times;
        for (const auto &event : events)
            times.append(event.toObject().value("time").toString());
        // The first one's "time" is wrong, as Cainiao sends it: its zone counts.
        // The last has neither, so Cainiao's own clock is all there is.
        QCOMPARE(times, QStringList({"2025-12-21 11:00", "2025-12-20 22:00", "2025-12-20 21:00", "2025-12-20 20:00", "2025-12-20 09:30"}));
    }

    // Asked too often, Cainiao sends a CAPTCHA page: the window says so, and
    // Cainiao is left alone for some hours, also after a restart.
    void cainiaoCaptchaPausesTracking() {
        const QByteArray page = "<!DOCTYPE html><html><body><punish-component /><script>"
                                "window._config_ = {\"renderTo\": \"#nocaptcha\"}</script></body></html>";
        QVERIFY(Cainiao::parse(page).blocked);
        QVERIFY(!Cainiao::parse(page).valid);
        QVERIFY(!Cainiao::parse("<html>Bad gateway</html>").blocked);
        QVERIFY(!Cainiao::parse(cainiaoPickup).blocked);

        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("cainiao"));
        QVERIFY(write(dir.filePath("cainiao/LP1.json"), page));
        const QString path = dir.filePath("parcels.json");
        const QString base = QUrl::fromLocalFile(dir.filePath("cainiao")).toString();
        const auto pausedUntil = [&] {
            Store store(path);
            return store.load() ? QDateTime::fromString(store.cainiaoPause(), Qt::ISODate) : QDateTime();
        };
        const auto pause = [&](const QDateTime &until) {
            Store store(path);
            store.load();
            store.setCainiaoPause(until.toString(Qt::ISODate));
            return store.save();
        };
        const QDateTime now = QDateTime::currentDateTime();
        {
            Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"), base);
            QVERIFY(backend.add("LP1", "Lamp"));
            backend.updateTracking();
            QTRY_VERIFY(!backend.updating());
            QVERIFY(backend.error().contains("CAPTCHA"));
            QVERIFY(backend.lastRefresh().isEmpty());
            QVERIFY(pausedUntil() > now.addSecs(5 * 3600));
            QVERIFY(pausedUntil() < now.addSecs(7 * 3600));
        }

        // Cainiao would answer again, but isn't asked during the pause.
        QVERIFY(write(dir.filePath("cainiao/LP1.json"), cainiaoPickup));
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"), base);
        const QDateTime until = pausedUntil();
        backend.updateTracking();
        QVERIFY(!backend.updating());
        QVERIFY(backend.error().contains(until.toString("HH:mm")));
        QCOMPARE(pausedUntil(), until);
        QVERIFY(backend.lastRefresh().isEmpty());
        QVERIFY(backend.parcels().first().toMap().value("status").toString() != "pickup");

        // Once it is over, tracking comes back and the message goes.
        QVERIFY(pause(now.addSecs(-60)));
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QCOMPARE(backend.parcels().first().toMap().value("status").toString(), QString("pickup"));
        QVERIFY(backend.error().isEmpty());

        // A pause set by a wrong clock doesn't last for days.
        QVERIFY(pause(now.addDays(30)));
        backend.updateTracking();
        QVERIFY(backend.updating());
        QTRY_VERIFY(!backend.updating());
        QVERIFY(backend.error().isEmpty());
    }

    void updateFetchesTrackingFromCainiao() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("cainiao"));
        QVERIFY(write(dir.filePath("cainiao/LP1.json"), cainiaoPickup));
        const QString path = dir.filePath("parcels.json");
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"), QUrl::fromLocalFile(dir.filePath("cainiao")).toString());
        QVERIFY(backend.add("LP1", "Lamp"));
        QVERIFY(backend.add("UNKNOWN", "Desk"));
        QVERIFY(backend.add("DONE", "Chair"));
        {
            Store store(path);
            QVERIFY(store.load());
            QVERIFY(store.update("DONE", {{"status", "delivered"}}));
            QVERIFY(store.save());
        }
        QTRY_COMPARE(backend.parcels().last().toMap().value("status").toString(), QString("delivered"));

        backend.updateTracking();
        QVERIFY(backend.updating());
        QTRY_VERIFY(!backend.updating());
        QVariantMap lamp;
        for (const auto &p : backend.parcels())
            if (p.toMap().value("number") == "LP1")
                lamp = p.toMap();
        QCOMPARE(lamp.value("status").toString(), QString("pickup"));
        QCOMPARE(lamp.value("carrier").toString(), QString("Cainiao"));
        QCOMPARE(lamp.value("tracker").toString(), QString("cainiao"));
        // One number Cainiao can't answer isn't an error; none answering is.
        QVERIFY(backend.error().isEmpty());
        QVERIFY(!backend.lastRefresh().isEmpty());

        QVERIFY(QFile::remove(dir.filePath("cainiao/LP1.json")));
        backend.updateTracking();
        QTRY_VERIFY(!backend.updating());
        QVERIFY(backend.error().contains("Cainiao"));
    }

    void unshippedOrdersWaitForTheirTrackingNumber() {
        QTemporaryDir dir;
        qputenv("PARCEL_DATA", dir.filePath("parcels.json").toUtf8());
        auto run = [](const QStringList &arguments) {
            QString out, err;
            QTextStream o(&out), e(&err);
            return Cli::run(arguments, o, e);
        };
        QCOMPARE(run({"order", "8200111", "--name", "Desk lamp"}), 0);
        QCOMPARE(run({"order", "8200111", "--name", "Again"}), 0);
        Store store(dir.filePath("parcels.json"));
        QVERIFY(store.load());
        QCOMPARE(store.parcels().size(), 1);
        QJsonObject waiting = store.parcels().first().toObject();
        QVERIFY(waiting.value("unshipped").toBool());
        QCOMPARE(waiting.value("source").toString(), QString("aliexpress"));

        // Cainiao isn't asked about an order number.
        Backend backend(dir.filePath("parcels.json"), dir.filePath("claude"), dir.filePath("parcel"),
                        QUrl::fromLocalFile(dir.filePath("nowhere")).toString());
        backend.updateTracking();
        QVERIFY(!backend.updating());

        // Shipped: the tracking number takes the order's place.
        QCOMPARE(run({"add", "LP777", "--source", "aliexpress", "--order", "8200111"}), 0);
        QVERIFY(store.load());
        QCOMPARE(store.parcels().size(), 1);
        const QJsonObject shipped = store.parcels().first().toObject();
        QCOMPARE(shipped.value("number").toString(), QString("LP777"));
        QCOMPARE(shipped.value("name").toString(), QString("Desk lamp"));
        QVERIFY(!shipped.contains("unshipped"));
        QCOMPARE(shipped.value("added").toString(), waiting.value("added").toString());

        // A removed order stays out.
        QCOMPARE(run({"order", "8200222", "--name", "Chair"}), 0);
        QCOMPARE(run({"remove", "8200222"}), 0);
        QCOMPARE(run({"order", "8200222", "--name", "Chair"}), 1);
        qunsetenv("PARCEL_DATA");
    }

    void storeRefusesABrokenFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("parcels.json"), "{ not json"));
        Store store(dir.filePath("parcels.json"));
        QString error;
        QVERIFY(!store.load(&error));
        QVERIFY(error.contains("not valid JSON"));
    }

    void cliWritesWhatClaudeFinds() {
        QTemporaryDir dir;
        qputenv("PARCEL_DATA", dir.filePath("parcels.json").toUtf8());
        auto run = [](const QStringList &arguments, QString *output = nullptr) {
            QString out, err;
            QTextStream o(&out), e(&err);
            const int code = Cli::run(arguments, o, e);
            o.flush();
            if (output)
                *output = out + err;
            return code;
        };
        QVERIFY(Cli::wantsWindow({}));
        QVERIFY(Cli::wantsWindow({"open"}));
        QCOMPARE(run({"add", "RB123IL", "--name", "Cable", "--source", "aliexpress", "--order", "42"}), 0);
        QCOMPARE(run({"update", "RB123IL", "--status", "pickup", "--summary", "At the post office",
                      "--events", R"([{"time":"2026-12-20 10:00","text":"Arrived","place":"Haifa"}])"}),
                 0);
        QString out;
        QCOMPARE(run({"update", "RB123IL", "--status", "lost"}, &out), 1);
        QVERIFY(out.contains("status must be one of"));
        QCOMPARE(run({"update", "RB123IL", "--events", "nope"}), 1);
        QCOMPARE(run({"update", "OTHER", "--status", "transit"}), 1);
        QCOMPARE(run({"add", "X1", "--source", "ebay"}), 1);
        QCOMPARE(run({"add", "X1", "--colour", "red"}), 1);

        QCOMPARE(run({"list", "--json"}, &out), 0);
        const QJsonArray list = QJsonDocument::fromJson(out.toUtf8()).array();
        QCOMPARE(list.size(), 1);
        const QJsonObject parcel = list.first().toObject();
        QCOMPARE(parcel.value("status").toString(), QString("pickup"));
        QCOMPARE(parcel.value("source").toString(), QString("aliexpress"));
        QCOMPARE(parcel.value("events").toArray().first().toObject().value("place").toString(), QString("Haifa"));

        QCOMPARE(run({"archive", "RB123IL"}), 0);
        QCOMPARE(run({"list"}, &out), 0);
        QVERIFY(out.contains("(archived)"));
        QCOMPARE(run({"unarchive", "RB123IL"}), 0);
        QCOMPARE(run({"archive", "NOPE"}), 1);

        QCOMPARE(run({"remove", "RB123IL"}), 0);
        QCOMPARE(run({"remove", "RB123IL"}), 1);

        // A refresh can't bring back what the user removed, by number or by
        // order; adding it by hand can.
        QCOMPARE(run({"removed", "--json"}, &out), 0);
        QCOMPARE(QJsonDocument::fromJson(out.toUtf8()).array().first().toObject().value("order").toString(), QString("42"));
        QCOMPARE(run({"add", "RB123IL", "--source", "aliexpress"}, &out), 1);
        QVERIFY(out.contains("was removed by the user"));
        QCOMPARE(run({"add", "NEW999", "--source", "aliexpress", "--order", "42"}), 1);
        QCOMPARE(run({"add", "RB123IL"}), 0);
        QCOMPARE(run({"removed", "--json"}, &out), 0);
        QVERIFY(QJsonDocument::fromJson(out.toUtf8()).array().isEmpty());
        qunsetenv("PARCEL_DATA");
    }

    void backendSortsAndFollowsTheFile() {
        QTemporaryDir dir;
        const QString path = dir.filePath("parcels.json");
        Backend backend(path, dir.filePath("claude"), dir.filePath("parcel"));
        QVERIFY(backend.parcels().isEmpty());
        QVERIFY(backend.add("AAA", "First"));
        QVERIFY(!backend.add(" ", "Empty"));

        // Another process (a refresh) writes the file; the window follows.
        Store store(path);
        QVERIFY(store.load());
        QVERIFY(store.add("BBB", "Second", "aliexpress", {}));
        QVERIFY(store.add("CCC", "Third", "aliexpress", {}));
        QVERIFY(store.update("AAA", {{"status", "delivered"}}));
        QVERIFY(store.update("CCC", {{"status", "problem"}}));
        QVERIFY(store.save());
        QTRY_COMPARE(backend.parcels().size(), 3);
        QStringList order;
        for (const auto &p : backend.parcels())
            order << p.toMap().value("number").toString();
        QCOMPARE(order, QStringList({"CCC", "BBB", "AAA"}));

        backend.remove("BBB");
        QCOMPARE(backend.parcels().size(), 2);
    }

    void refreshRunsClaudeInChrome() {
        QTemporaryDir dir;
        Backend backend(dir.filePath("parcels.json"), fakeClaude(dir.path(), 0), "/opt/parcel");
        QVERIFY(backend.lastRefresh().isEmpty());
        backend.refresh();
        QVERIFY(backend.refreshing());
        QTRY_VERIFY(!backend.refreshing());
        QCOMPARE(backend.progress(), QString("Updated 2 parcels."));
        QVERIFY(backend.error().isEmpty());
        QVERIFY(!backend.lastRefresh().isEmpty());

        // The log says what Claude did, and the one before it is kept.
        QFile log(backend.logPath());
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QString written = QString::fromUtf8(log.readAll());
        QVERIFY(written.contains("Refresh started"));
        QVERIFY(written.contains("https://www.aliexpress.com/p/order/index.html"));
        QVERIFY(written.contains("Updated 2 parcels."));
        QVERIFY(written.contains("claude exited with 0"));
        log.close();
        backend.refresh();
        QTRY_VERIFY(!backend.refreshing());
        QVERIFY(QFile::exists(backend.logPath() + ".1"));

        QFile args(dir.filePath("args"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        const QString recorded = QString::fromUtf8(args.readAll());
        QVERIFY(recorded.contains("--chrome\n"));
        QVERIFY(recorded.contains("Bash(/opt/parcel *)"));
        QVERIFY(recorded.contains("dontAsk"));
        QVERIFY(recorded.contains("--model\nsonnet\n"));
        QVERIFY(recorded.contains("as its own Bash call"));
        QVERIFY(recorded.contains("/opt/parcel list --json"));
        QVERIFY(!recorded.contains("amazon"));
        // Israel Post comes before the general trackers.
        QVERIFY(recorded.indexOf("doar.israelpost.co.il") < recorded.indexOf("parcelsapp.com"));
        QVERIFY(!recorded.contains("{{PARCEL}}"));
    }

    void refreshSaysWhyItFailed() {
        QTemporaryDir dir;
        Backend failing(dir.filePath("parcels.json"), fakeClaude(dir.path(), 1), "/opt/parcel");
        failing.refresh();
        QTRY_VERIFY(!failing.refreshing());
        QVERIFY(failing.error().contains("Updated 2 parcels."));
        QVERIFY(failing.lastRefresh().isEmpty());

        Backend missing(dir.filePath("parcels.json"), dir.filePath("no-such-claude"), "/opt/parcel");
        missing.refresh();
        QTRY_VERIFY(!missing.error().isEmpty());
        QVERIFY(!missing.refreshing());
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.filePath("parcels.json"), dir.filePath("claude"), dir.filePath("parcel"));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *empty = item(window->contentItem(), "empty");
        QVERIFY(empty && empty->isVisible());

        // A becomes the add dialog; typing goes into its fields, not shortcuts.
        auto *addDialog = window->findChild<QObject *>("addDialog");
        QTest::keyClick(window, 'A');
        QTRY_VERIFY(addDialog->property("opened").toBool());
        type(window, "rr 123 il");
        QTest::keyClick(window, Qt::Key_Return);
        type(window, "Quiet keyboard");
        QTest::keyClick(window, Qt::Key_Return);
        // Wait until it has animated out: until then its field keeps the
        // keyboard, and claims editing keys such as Delete.
        QTRY_VERIFY(!addDialog->property("visible").toBool());
        QCOMPARE(backend.parcels().size(), 1);
        QCOMPARE(backend.parcels().first().toMap().value("number").toString(), QString("RR123IL"));
        QCOMPARE(backend.parcels().first().toMap().value("name").toString(), QString("Quiet keyboard"));
        QTRY_VERIFY(!empty->isVisible());
        auto *name = item(window->contentItem(), "detailName");
        QVERIFY(name);
        QCOMPARE(name->property("text").toString(), QString("Quiet keyboard"));

        // A package with several orders says how many, and lists them.
        auto *contents = item(window->contentItem(), "items");
        QVERIFY(contents && !contents->isVisible());
        {
            Store store(dir.filePath("parcels.json"));
            QVERIFY(store.load());
            QVERIFY(store.add("RR123IL", {}, {}, "1"));
            QVERIFY(store.addItems("RR123IL", {QJsonObject{{"order", "2"}, {"name", "Badge"}}, QJsonObject{{"order", "3"}, {"name", "Lamp"}}}));
            QVERIFY(store.save());
        }
        QTRY_COMPARE(name->property("text").toString(), QString("Quiet keyboard + 2 more"));
        QTRY_VERIFY(contents->isVisible());
        QCOMPARE(contents->property("count").toInt(), 3);

        // Delete asks first; Escape keeps the parcel.
        auto *removeDialog = window->findChild<QObject *>("removeDialog");
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(removeDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!removeDialog->property("visible").toBool());
        QCOMPARE(backend.parcels().size(), 1);

        // E archives it: it leaves the main view for the archive tab, and
        // Tab switches to the archive, where E restores it.
        QTest::keyClick(window, 'E');
        QCOMPARE(backend.parcels().size(), 0);
        QCOMPARE(backend.archived().size(), 1);
        QTRY_VERIFY(empty->isVisible());
        QCOMPARE(item(window->contentItem(), "archiveTab")->property("text").toString(), QString("Archive (1)"));
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(!empty->isVisible());
        QCOMPARE(name->property("text").toString(), QString("Quiet keyboard + 2 more"));
        QCOMPARE(item(window->contentItem(), "archiveButton")->property("text").toString(), QString("Restore"));
        QTest::keyClick(window, 'E');
        QCOMPARE(backend.parcels().size(), 1);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(!empty->isVisible());

        // The refresh button's caption reads on the accent.
        auto *button = item(window->contentItem(), "refreshButton");
        QVERIFY(button);
        QCOMPARE(button->property("contentItem").value<QQuickItem *>()->property("color").value<QColor>(),
                 theme.accentForeground());

        auto *help = window->findChild<QObject *>("help");
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(ParcelTests)
#include "parcel_tests.moc"
