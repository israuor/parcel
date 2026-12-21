#include <QDir>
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

#include "backend.h"
#include "cainiao.h"
#include "cli.h"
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

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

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
        QCOMPARE(run({"add", "X1", "--source", "amazon"}), 1);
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
        QCOMPARE(name->property("text").toString(), QString("Quiet keyboard"));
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
