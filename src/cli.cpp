#include "cli.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "backend.h"
#include "mail.h"
#include "store.h"

#include <QCoreApplication>
#include <QEventLoop>

namespace {

const char *usage =
    "Usage: parcel [open]\n"
    "       parcel list [--json]\n"
    "       parcel add <number> [--name TEXT] [--source manual|aliexpress|amazon|iherb] [--order ID]\n"
    "       parcel order <order id> [--name TEXT] [--source aliexpress|amazon|iherb]   an order not shipped yet\n"
    "       parcel update <number> [--status pending|transit|pickup|delivered|problem]\n"
    "                     [--summary TEXT] [--carrier TEXT] [--eta TEXT] [--name TEXT]\n"
    "                     [--events JSON-ARRAY]\n"
    "       parcel archive <number>\n"
    "       parcel unarchive <number>\n"
    "       parcel track             read new shop emails (with Gmail connected), then fetch tracking\n"
    "                                from Cainiao, or iHerb, for parcels not yet delivered\n"
    "       parcel mail connect      give Parcel read-only access to Gmail (opens the browser)\n"
    "       parcel mail disconnect   forget that access\n"
    "       parcel mail status       say whether Gmail is connected\n"
    "       parcel mail show <id>    show what Parcel reads from one email (html <id>: its HTML)\n"
    "       parcel remove <number>\n"
    "       parcel removed [--json]   numbers and orders the user removed\n"
    "Data: $PARCEL_DATA, or ~/.local/share/parcel/parcels.json\n";

// The value after each --option, and the words that aren't options.
struct Parsed {
    QStringList words;
    QMap<QString, QString> options;
    QString error;
};

Parsed parse(const QStringList &arguments, const QStringList &known) {
    Parsed p;
    for (int i = 0; i < arguments.size(); ++i) {
        const QString &a = arguments[i];
        if (a == "--json") {
            p.options.insert("json", "1");
        } else if (a.startsWith("--")) {
            const QString key = a.mid(2);
            if (!known.contains(key)) {
                p.error = "unknown option " + a;
                return p;
            }
            if (i + 1 >= arguments.size()) {
                p.error = a + " needs a value";
                return p;
            }
            p.options.insert(key, arguments[++i]);
        } else {
            p.words << a;
        }
    }
    return p;
}

} // namespace

bool Cli::wantsWindow(const QStringList &arguments) {
    return arguments.isEmpty() || arguments.first() == "open";
}

int Cli::run(const QStringList &arguments, QTextStream &out, QTextStream &err) {
    if (wantsWindow(arguments))
        return -1;
    const QString command = arguments.first();
    if (command == "--help" || command == "-h" || command == "help") {
        out << usage;
        return 0;
    }
    if (command == "--version") {
        out << "parcel 0.1.0\n";
        return 0;
    }

    const Parsed p = parse(arguments.mid(1), {"name", "source", "order", "status", "summary", "carrier", "eta", "events"});
    if (!p.error.isEmpty()) {
        err << "parcel: " << p.error << "\n";
        return 1;
    }

    Store store;
    QString error;
    if (!store.load(&error)) {
        err << "parcel: " << error << "\n";
        return 1;
    }

    if (command == "list") {
        if (p.options.contains("json")) {
            out << QJsonDocument(store.parcels()).toJson();
        } else {
            for (const auto &value : store.parcels()) {
                const QJsonObject o = value.toObject();
                out << o.value("number").toString() << "\t" << o.value("status").toString()
                    << (o.value("archived").toBool() ? " (archived)" : "") << "\t"
                    << o.value("name").toString()
                    << (o.value("items").toArray().size() > 1 ? QStringLiteral(" + %1 more").arg(o.value("items").toArray().size() - 1) : QString())
                    << "\t" << o.value("summary").toString() << "\n";
            }
        }
        return 0;
    }

    if (command == "track") {
        Backend backend(store.path());
        QEventLoop loop;
        QObject::connect(&backend, &Backend::updatingChanged, &loop, [&] {
            if (!backend.updating())
                loop.quit();
        });
        backend.updateTracking();
        if (backend.updating())
            loop.exec();
        if (!backend.error().isEmpty()) {
            err << "parcel: " << backend.error() << "\n";
            return 1;
        }
        for (const auto &value : backend.parcels()) {
            const QVariantMap p = value.toMap();
            out << p.value("number").toString() << "\t" << p.value("status").toString() << "\t"
                << p.value("summary").toString() << "\n";
        }
        return 0;
    }

    if (command == "mail") {
        // A refresh's Claude records parcels; it has no business here.
        if (!qEnvironmentVariable("PARCEL_REFRESH").isEmpty()) {
            err << "parcel: mail commands aren't for a refresh\n";
            return 1;
        }
        const QString sub = p.words.value(0);
        Backend backend(store.path());
        if (sub == "status") {
            out << (backend.mailConnected() ? "Gmail is connected (read-only).\n" : "Gmail isn't connected: run parcel mail connect.\n");
            return 0;
        }
        if (sub == "disconnect") {
            backend.disconnectMail();
            out << "ok\n";
            return 0;
        }
        if (sub == "connect") {
            QEventLoop loop;
            QString failure;
            QObject::connect(&backend.google(), &GoogleAuth::failed, &loop, [&](const QString &why) {
                failure = why;
                loop.quit();
            });
            QObject::connect(&backend.google(), &GoogleAuth::connectedChanged, &loop, &QEventLoop::quit);
            out << "Sign in to Google in the browser that opens…\n";
            out.flush();
            backend.google().connectAccount();
            if (backend.google().connecting())
                loop.exec();
            if (!backend.mailConnected()) {
                err << "parcel: " << (failure.isEmpty() ? QStringLiteral("Gmail wasn't connected") : failure) << "\n";
                return 1;
            }
            out << "Gmail is connected. parcel track, or the app, reads AliExpress's emails now.\n";
            return 0;
        }
        if ((sub == "show" || sub == "html") && p.words.size() == 2) {
            Gmail gmail(&backend.google());
            QEventLoop loop;
            QString subject, html, failure;
            QString from;
            QObject::connect(&gmail, &Gmail::fetched, &loop, [&](const QString &s, const QString &h, const QString &f, const QString &e) {
                subject = s;
                html = h;
                from = f;
                failure = e;
                loop.quit();
            });
            gmail.fetch(p.words[1]);
            loop.exec();
            if (!failure.isEmpty()) {
                err << "parcel: " << failure << "\n";
                return 1;
            }
            if (sub == "html") {
                out << html;
                return 0;
            }
            const Mail::Notice n = Mail::read(subject, html, {}, from);
            static const char *kinds[] = {"none", "ordered", "shipped", "package", "cancelled"};
            out << "Subject: " << subject << "\nKind: " << kinds[n.kind] << "\nOrders: " << n.orders.join(", ")
                << "\nNumber: " << n.number << "\nName: " << n.name << "\nStatus: " << n.status
                << "\nSummary: " << n.summary << "\nCarrier: " << n.carrier << "\nExpected: " << n.eta << "\nLink: " << n.link << "\nImage: " << n.image << "\n";
            for (const Mail::Item &item : n.items)
                out << "Item: " << item.order << "\t" << item.name << "\t" << item.image << "\n";
            return 0;
        }
        err << "parcel: mail takes connect, disconnect, status, show <id> or html <id>\n" << usage;
        return 1;
    }

    if (command == "removed") {
        if (p.options.contains("json")) {
            out << QJsonDocument(store.removed()).toJson();
        } else {
            for (const auto &value : store.removed())
                out << value.toObject().value("number").toString() << "\t" << value.toObject().value("order").toString()
                    << "\n";
        }
        return 0;
    }

    if (p.words.size() != 1) {
        err << "parcel: " << command << " takes one tracking number\n" << usage;
        return 1;
    }
    const QString number = p.words.first();

    if (command == "add") {
        const QString source = p.options.value("source", "manual");
        if (!QStringList{"manual", "aliexpress", "amazon", "iherb"}.contains(source)) {
            err << "parcel: unknown source " << source << "\n";
            return 1;
        }
        // A refresh adds shop parcels; one the user removed stays removed.
        // Adding a number by hand brings it back.
        if (source != "manual" && store.wasRemoved(number, p.options.value("order"))) {
            err << "parcel: " << number << " was removed by the user; leave it out\n";
            return 1;
        }
        if (source == "manual")
            store.forget(number);
        if (!store.add(number, p.options.value("name"), source, p.options.value("order"))) {
            err << "parcel: empty tracking number\n";
            return 1;
        }
    } else if (command == "order") {
        const QString source = p.options.value("source", "aliexpress");
        if (store.wasRemoved(number, number)) {
            err << "parcel: order " << number << " was removed by the user; leave it out\n";
            return 1;
        }
        if (!store.addOrder(number, p.options.value("name"), source)) {
            err << "parcel: empty order number\n";
            return 1;
        }
    } else if (command == "update") {
        QJsonObject fields;
        for (const QString key : {"status", "summary", "carrier", "eta", "name"})
            if (p.options.contains(key))
                fields.insert(key, p.options.value(key));
        if (fields.contains("status") && !Store::statuses().contains(fields.value("status").toString())) {
            err << "parcel: status must be one of " << Store::statuses().join(", ") << "\n";
            return 1;
        }
        if (p.options.contains("events")) {
            const QJsonDocument events = QJsonDocument::fromJson(p.options.value("events").toUtf8());
            if (!events.isArray()) {
                err << "parcel: --events must be a JSON array\n";
                return 1;
            }
            fields.insert("events", events.array());
        }
        if (!store.update(number, fields)) {
            err << "parcel: " << number << " is not tracked; add it first\n";
            return 1;
        }
    } else if (command == "archive" || command == "unarchive") {
        if (!store.setArchived(number, command == "archive")) {
            err << "parcel: " << number << " is not tracked\n";
            return 1;
        }
    } else if (command == "remove") {
        if (!store.remove(number)) {
            err << "parcel: " << number << " is not tracked\n";
            return 1;
        }
    } else {
        err << "parcel: unknown command " << command << "\n" << usage;
        return 1;
    }

    if (!store.save(&error)) {
        err << "parcel: " << error << "\n";
        return 1;
    }
    out << "ok\n";
    return 0;
}
