#include <catch2/catch_test_macros.hpp>

#include "app/pos_json.hh"
#include "layout_fixture.hh"
#include "layoutcontroller.hh"
#include "pos_fixture.hh"
#include "print/spooler.hh"
#include "print/ticket_printer.hh"
#include "print/tickets.hh"
#include "qt_catch.hh"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointingDevice>
#include <algorithm>
#include <functional>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace vt;

// A tuckshop: a food truck's counter where one order is several children's
// bags. A parent orders for two children, each a bag for Little Lunch and
// one for Big Lunch, and pays once. The order is rung in, then packed: an
// item goes in a bag on the Bags screen, and a bag is a child's for a
// break; every bag is a slip of its own.

namespace {

app::PosData tuckshopData()
{
    app::PosData d = test::seedPosData();
    d.settings.serviceMode = "tuckshop";
    d.settings.truckNoLogin = true;
    // One printer packs the bags (a drink isn't the bar's here).
    for (core::MenuItem &m : d.menu)
        m.printer = "kitchen";
    return d;
}

QString readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

// The lines of the open check: {name, seat, course}.
QStringList linesOf(const app::PosService &pos)
{
    QStringList out;
    for (const QVariant &v : pos.lines()) {
        const QVariantMap l = v.toMap();
        out << u"%1/%2/%3"_s.arg(l[u"name"_s].toString()).arg(l[u"seat"_s].toInt()).arg(l[u"course"_s].toInt());
    }
    return out;
}

// A visible item by its objectName (Repeater items are not QObject children).
QQuickItem *named(QQuickItem *root, const QString &name)
{
    for (QQuickItem *item : root->childItems()) {
        if (!item->isVisible())
            continue;
        if (item->objectName() == name)
            return item;
        if (QQuickItem *hit = named(item, name))
            return hit;
    }
    return nullptr;
}

} // namespace

TEST_CASE("Tuckshop: a food truck's counter, its breaks by name", "[tuckshop]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);

    CHECK(pos.serviceMode() == u"tuckshop"_s);
    CHECK(pos.tuckshop());
    CHECK(pos.counterMode());
    CHECK(pos.loggedIn());
    CHECK(pos.userName() == u"Counter"_s);
    // Its screens are a truck's; `tuckshop` and the breaks say the rest.
    const QVariantMap info = pos.serviceInfo();
    CHECK(info[u"mode"_s].toString() == u"foodTruck"_s);
    CHECK(info[u"tuckshop"_s].toBool());
    CHECK(info[u"breaks"_s].toStringList() == QStringList{u"Little Lunch"_s, u"Big Lunch"_s});
    CHECK(info[u"numbers"_s].toBool());

    // A food truck isn't one.
    app::PosData truck = test::seedPosData();
    truck.settings.serviceMode = "foodTruck";
    app::PosShared truckShared(truck, nullptr);
    app::PosService other(&truckShared, u"Truck"_s);
    CHECK_FALSE(other.tuckshop());
    CHECK_FALSE(other.serviceInfo()[u"tuckshop"_s].toBool());
    CHECK(other.serviceInfo()[u"breaks"_s].toStringList().isEmpty());
}

// The whole order rung in, then packed: Sam's and Mia's, a bag each for
// Little Lunch and Big Lunch. Returns the lines' ids, as rung in.
static QList<qint64> ringAndPack(app::PosService &pos)
{
    for (const QString &item : {u"classic-burger"_s, u"water"_s, u"house-salad"_s, u"cheeseburger"_s, u"soda"_s})
        REQUIRE(pos.addItem(item));
    QList<qint64> ids;
    for (const QVariant &v : pos.lines())
        ids << v.toMap()[u"id"_s].toLongLong();
    REQUIRE(pos.moveToBag({ids[0], ids[1]}, -1) == 1);   // the burger and the water: a new bag
    REQUIRE(pos.moveToBag({ids[2]}, -1) == 2);
    REQUIRE(pos.moveToBag({ids[3]}, -1) == 3);
    REQUIRE(pos.moveToBag({ids[4]}, -1) == 4);
    REQUIRE(pos.setBag(1, u"Sam 3B"_s, 1));
    REQUIRE(pos.setBag(2, u"Sam 3B"_s, 2));
    REQUIRE(pos.setBag(3, u"Mia 1A"_s, 1));
    REQUIRE(pos.setBag(4, u"Mia 1A"_s, 2));
    return ids;
}

TEST_CASE("Tuckshop: the order rung in, then packed into bags", "[tuckshop]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);

    // Rung in as any order: nothing in a bag.
    REQUIRE(pos.addItem(u"classic-burger"_s));
    REQUIRE(pos.addItem(u"water"_s));
    pos.setNextQuantity(3);
    REQUIRE(pos.addItem(u"soda"_s));
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/0/1"_s, u"Water/0/1"_s, u"Soda/0/1"_s});
    CHECK(pos.lines().at(2).toMap()[u"quantity"_s].toInt() == 3);
    CHECK(pos.checkInfo()[u"orderNumber"_s].toInt() == 1);
    const auto id = [&](int line) { return pos.lines().at(line).toMap()[u"id"_s].toLongLong(); };
    const qint64 burger = id(0), water = id(1), sodas = id(2);

    // Two items into a new bag: bag 1, the first break until someone says.
    CHECK(pos.moveToBag({burger, water}, -1) == 1);
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/1"_s, u"Water/1/1"_s, u"Soda/0/1"_s});
    // Whose it is and its break; what's in it is for that break.
    REQUIRE(pos.setBag(1, u"  Sam   3B "_s, 2));
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap() == QVariantMap{{u"1"_s, u"Sam 3B"_s}});
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap() == QVariantMap{{u"1"_s, 2}});
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/2"_s, u"Water/1/2"_s, u"Soda/0/1"_s});

    // Two of the three sodas into it: the line split, one left in no bag.
    CHECK(pos.moveToBag({sodas}, 1, 2) == 1);
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/2"_s, u"Water/1/2"_s, u"Soda/0/1"_s, u"Soda/1/2"_s});
    CHECK(pos.lines().at(2).toMap()[u"quantity"_s].toInt() == 1);
    CHECK(pos.lines().at(3).toMap()[u"quantity"_s].toInt() == 2);
    // The last one into another bag; that one's named, its break the first.
    CHECK(pos.moveToBag({sodas}, -1) == 2);
    REQUIRE(pos.setBag(2, u"Mia"_s, 1));
    CHECK(linesOf(pos).at(2) == u"Soda/2/1"_s);
    // A bag's break changed: everything in it.
    REQUIRE(pos.setBag(1, u"Sam 3B"_s, 1));
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/1"_s, u"Water/1/1"_s, u"Soda/2/1"_s, u"Soda/1/1"_s});
    REQUIRE(pos.setBag(1, u"Sam 3B"_s, 9));   // one of the day's: the last
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap()[u"1"_s].toInt() == 2);
    // Out of the bags again.
    CHECK(pos.moveToBag({water}, 0) == 0);
    CHECK(linesOf(pos).at(1) == u"Water/0/1"_s);

    // A name put right, or gone ("Bag 2" again).
    REQUIRE(pos.setBag(2, u"Mia 1A"_s, 1));
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap()[u"2"_s].toString() == u"Mia 1A"_s);
    REQUIRE(pos.setBag(2, QString(), 1));
    CHECK_FALSE(pos.checkInfo()[u"seatNames"_s].toMap().contains(u"2"_s));
    CHECK_FALSE(pos.setBag(0, u"Nobody"_s, 1));
    CHECK(pos.moveToBag({}, 1) == -1);

    // An empty bag, made and gone; one with something in it stays.
    REQUIRE(pos.setBag(3, u"Spare"_s, 1));
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap().contains(u"3"_s));
    REQUIRE(pos.removeBag(3));
    CHECK_FALSE(pos.checkInfo()[u"seatNames"_s].toMap().contains(u"3"_s));
    CHECK_FALSE(pos.checkInfo()[u"seatBreaks"_s].toMap().contains(u"3"_s));
    CHECK_FALSE(pos.removeBag(1));

    // A break isn't a course to fire later: nothing is held.
    CHECK(pos.checkInfo()[u"heldCount"_s].toInt() == 0);
    for (const QVariant &v : pos.lines())
        CHECK_FALSE(v.toMap()[u"held"_s].toBool());

    // Copy this Bag: its name in a new, empty bag, for the other break.
    REQUIRE(pos.setBag(1, u"Sam 3B"_s, 1));
    const QStringList before = linesOf(pos);
    CHECK(pos.copyBag(1) == 3);
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap()[u"3"_s].toString() == u"Sam 3B"_s);
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap()[u"3"_s].toInt() == 2);
    CHECK(linesOf(pos) == before);   // nothing in it, nothing added to the order
    CHECK(pos.copyBag(3) == 4);      // Big Lunch's copy: Little Lunch
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap()[u"4"_s].toInt() == 1);
    CHECK(pos.copyBag(2) == -1);     // no name: nothing to copy
    CHECK(pos.copyBag(0) == -1);
}

TEST_CASE("Tuckshop: two children, a bag each a break, paid once", "[tuckshop]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);

    ringAndPack(pos);
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/1"_s, u"Water/1/1"_s, u"House Salad/2/2"_s,
                                     u"Cheeseburger/3/1"_s, u"Soda/4/2"_s});

    // Whose and when are the order's: saved with it.
    const core::Check &open = shared.open.begin()->second;
    const std::optional<core::Check> back = app::checkFromJson(app::toJson(open));
    REQUIRE(back);
    CHECK(back->seatNames == std::map<int, std::string>{{1, "Sam 3B"}, {2, "Sam 3B"}, {3, "Mia 1A"}, {4, "Mia 1A"}});
    CHECK(back->seatCourses == std::map<int, int>{{1, 1}, {2, 2}, {3, 1}, {4, 2}});
    CHECK(back->seatName(7).empty());
    CHECK(back->seatCourse(7) == 1);

    // Paid as any order, once.
    pos.openDrawerSession();
    REQUIRE(pos.tender(u"cash"_s));
    REQUIRE(pos.closeCheck());
    CHECK(shared.closedToday.back().seatNames.size() == 4);
    CHECK(shared.closedToday.back().lines.size() == 5);

    // Bags are a tuckshop's.
    app::PosData truck = test::seedPosData();
    truck.settings.serviceMode = "foodTruck";
    truck.settings.truckNoLogin = true;
    app::PosShared truckShared(truck, nullptr);
    app::PosService other(&truckShared, u"Truck"_s);
    REQUIRE(other.addItem(u"soda"_s));
    CHECK_FALSE(other.setBag(1, u"Sam"_s, 1));
    CHECK(other.moveToBag({other.lines().at(0).toMap()[u"id"_s]}, -1) == -1);
}

TEST_CASE("Tuckshop: a slip a bag, everything in the bag on it", "[tuckshop][print]")
{
    QTemporaryDir dir;
    app::PosShared shared(tuckshopData(), nullptr);
    print::PrintSpooler spooler;
    print::TicketPrinter printer(spooler, dir.path());
    shared.printer = &printer;
    app::PosService pos(&shared, u"Tuckshop"_s);

    ringAndPack(pos);
    // One more bag nobody named, and something in no bag at all.
    REQUIRE(pos.addItem(u"iced-tea"_s));
    REQUIRE(pos.moveToBag({pos.lines().last().toMap()[u"id"_s]}, -1) == 5);
    REQUIRE(pos.addItem(u"coffee"_s));
    pos.openDrawerSession();
    REQUIRE(pos.tender(u"cash"_s));
    REQUIRE(pos.closeCheck());   // paying sends it: every bag at once
    REQUIRE(spooler.waitIdle(5000));

    const QString kitchen = readFile(dir.filePath(u"kitchen.txt"_s));
    INFO(kitchen.toStdString());
    if (const QByteArray shots = qgetenv("VTM_SHOTS"); !shots.isEmpty()) {   // the slips, to look at
        QFile::remove(QString::fromLocal8Bit(shots) + u"/tuckshop-bag-slips.txt"_s);
        QFile::copy(dir.filePath(u"kitchen.txt"_s), QString::fromLocal8Bit(shots) + u"/tuckshop-bag-slips.txt"_s);
    }
    // What's in no bag first; then Little Lunch's bags, then Big Lunch's.
    const qsizetype noBag = kitchen.indexOf(u"1 Coffee"_s);
    const qsizetype samLittle = kitchen.indexOf(u"SAM 3B\n"_s);
    const qsizetype miaLittle = kitchen.indexOf(u"MIA 1A\n"_s);
    const qsizetype unnamed = kitchen.indexOf(u"BAG 5\n"_s);
    const qsizetype samBig = kitchen.indexOf(u"SAM 3B\n"_s, samLittle + 1);
    const qsizetype miaBig = kitchen.indexOf(u"MIA 1A\n"_s, miaLittle + 1);
    REQUIRE(noBag >= 0);
    REQUIRE(samLittle > noBag);
    REQUIRE(miaLittle > samLittle);
    REQUIRE(unnamed > miaLittle);     // (the first break, until someone says)
    REQUIRE(samBig > unnamed);
    REQUIRE(miaBig > samBig);
    CHECK(kitchen.count(u"LITTLE LUNCH"_s) == 3);
    CHECK(kitchen.count(u"BIG LUNCH"_s) == 2);
    CHECK(kitchen.count(u"KITCHEN"_s) == 6);   // six slips
    CHECK_FALSE(kitchen.left(samLittle).contains(u"LUNCH"_s));
    const QString sams = kitchen.mid(samLittle, miaLittle - samLittle);
    CHECK(sams.contains(u"1 Classic Burger"_s));
    CHECK(sams.contains(u"1 Water"_s));          // the kitchen doesn't make it: in the bag all the same
    CHECK_FALSE(sams.contains(u"House Salad"_s));
    CHECK_FALSE(sams.contains(u"Cheeseburger"_s));
    const QString last = kitchen.mid(miaBig);
    CHECK(last.contains(u"BIG LUNCH"_s));
    CHECK(last.contains(u"1 Soda"_s));
    CHECK_FALSE(last.contains(u"Cheeseburger"_s));
    CHECK_FALSE(kitchen.contains(u"S1 "_s));
    CHECK_FALSE(kitchen.contains(u"COURSE"_s));
    CHECK(kitchen.count(u"#1"_s) >= 6);
}

TEST_CASE("Tuckshop: a sale over the counter is a ticket as ever", "[tuckshop][print]")
{
    QTemporaryDir dir;
    app::PosShared shared(tuckshopData(), nullptr);
    print::PrintSpooler spooler;
    print::TicketPrinter printer(spooler, dir.path());
    shared.printer = &printer;
    app::PosService pos(&shared, u"Tuckshop"_s);

    // Nobody's bag: one ticket, what the kitchen makes on it.
    REQUIRE(pos.addItem(u"classic-burger"_s));
    REQUIRE(pos.addItem(u"water"_s));
    pos.openDrawerSession();
    REQUIRE(pos.tender(u"cash"_s));
    REQUIRE(pos.closeCheck());
    REQUIRE(spooler.waitIdle(5000));

    const QString kitchen = readFile(dir.filePath(u"kitchen.txt"_s));
    INFO(kitchen.toStdString());
    CHECK(kitchen.contains(u"1 Classic Burger"_s));
    CHECK_FALSE(kitchen.contains(u"Water"_s));
    CHECK_FALSE(kitchen.contains(u"LITTLE LUNCH"_s));
    CHECK(kitchen.count(u"KITCHEN"_s) == 1);
}

TEST_CASE("Tuckshop: a ticket's seat is its guest's name when someone said it", "[tuckshop][print]")
{
    // A restaurant's too: "Grandma" instead of "S2".
    const auto seed = test::seedPosData();
    core::Check c;
    c.id = 7;
    c.label = "Table 4";
    core::OrderLine l;
    l.id = 1;
    l.itemId = "house-salad";
    l.name = "House Salad";
    l.seat = 2;
    c.lines.push_back(l);
    l.id = 2;
    l.seat = 3;
    c.lines.push_back(l);
    c.seatNames[2] = "Grandma";
    const print::TicketContext ctx{seed.settings, [](std::int64_t) { return std::string("Sep 29, 2026 10:31 AM"); },
                                   [](std::int64_t) { return std::string("10:31 AM"); }, 0};
    const std::string k = print::renderText(print::kitchenTicket(c, c.lines, "Kitchen", false, ctx), 42);
    INFO(k);
    CHECK(k.find("Grandma 1 House Salad") != std::string::npos);
    CHECK(k.find("S3 1 House Salad") != std::string::npos);
}

TEST_CASE("Tuckshop: the breaks are the store's to name", "[tuckshop]")
{
    app::PosData d = tuckshopData();
    app::PosShared shared(d, nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    REQUIRE(pos.loginWithPin(u"1234"_s));   // the manager steps in

    QVariantMap store = pos.adminRecords(u"store"_s).value(0).toMap();
    CHECK(store[u"tuckshopBreaks"_s].toString() == u"Little Lunch\nBig Lunch"_s);
    store[u"tuckshopBreaks"_s] = u"Morning Tea\nFirst Break\n\nSecond Break"_s;
    REQUIRE(pos.adminSave(u"store"_s, 0, store));
    CHECK(shared.settings.tuckshopBreaks == std::vector<std::string>{"Morning Tea", "First Break", "Second Break"});
    CHECK(shared.settings.tuckshopBreak(2) == "First Break");
    CHECK(shared.settings.tuckshopBreak(4).empty());
    CHECK(pos.serviceInfo()[u"breaks"_s].toStringList().size() == 3);

    // None said: the usual two again. And they're saved with the settings.
    store[u"tuckshopBreaks"_s] = QString();
    REQUIRE(pos.adminSave(u"store"_s, 0, store));
    CHECK(shared.settings.tuckshopBreaks == std::vector<std::string>{"Little Lunch", "Big Lunch"});
    core::PosSettings named = shared.settings;
    named.tuckshopBreaks = {"Recess", "Lunch"};
    CHECK(app::settingsFromJson(app::toJson(named)).tuckshopBreaks == named.tuckshopBreaks);

    // The mode is one of the store's ways to serve, and a screen's.
    store[u"serviceMode"_s] = u"foodTruck"_s;
    REQUIRE(pos.adminSave(u"store"_s, 0, store));
    CHECK_FALSE(shared.settings.servesTuckshop());
    store[u"serviceMode"_s] = u"tuckshop"_s;
    REQUIRE(pos.adminSave(u"store"_s, 0, store));
    CHECK(shared.settings.servesTuckshop());
}

TEST_CASE("Tuckshop screen: the Bags screen, as a finger uses it", "[tuckshop][ui]")
{
    auto l = test::loadTestLayout();
    REQUIRE(l);
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    LayoutController c(*l);
    c.setMealPeriod(u"lunch"_s);
    c.setPos(&pos);
    QQmlApplicationEngine engine;
    // The till's screen: 1920 × 1080, the screen's own keys.
    engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 1920}, {u"height"_s, 1080},
                                 {u"touchKeyboard"_s, true}});
    engine.loadFromModule("ViewTouch", "Main");
    REQUIRE_FALSE(engine.rootObjects().isEmpty());
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    REQUIRE(window);
    REQUIRE(QTest::qWaitForWindowExposed(window));
    QTest::qWait(50);
    QQuickItem *root = window->contentItem();
    // Everything on screen, the popups' too (they're the overlay's children).
    const auto find = [&](const QString &name) -> QQuickItem * {
        if (QQuickItem *hit = named(root, name))
            return hit;
        for (QQuickItem *top : window->contentItem()->parentItem() ? window->contentItem()->parentItem()->childItems() : QList<QQuickItem *>())
            if (QQuickItem *hit = named(top, name))
                return hit;
        return nullptr;
    };
    // A finger's tap (the till is a touch screen), not a mouse's click: a
    // touch is offered to what's behind a key too.
    QPointingDevice *finger = QTest::createTouchDevice();
    const auto tapItem = [&](QQuickItem *item) {
        REQUIRE(item);
        const QPoint at = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
        QTest::touchEvent(window, finger).press(0, at, window);
        QTest::qWait(30);
        QTest::touchEvent(window, finger).release(0, at, window);
        QTest::qWait(80);
    };
    const auto tap = [&](const QString &name) { INFO(name.toStdString()); tapItem(find(name)); };
    const auto text = [&](const QString &name) {
        QQuickItem *item = find(name);
        return item ? item->property("text").toString() : u"(not on screen)"_s;
    };
    const auto shot = [&](const char *name) {
        if (const QByteArray dir = qgetenv("VTM_SHOTS"); !dir.isEmpty())
            window->grabWindow().save(QString::fromLocal8Bit(dir) + u'/' + QString::fromLatin1(name) + u".png"_s);
    };
    // A key of the screen's keyboard: by what it says, or what it is ("enter").
    const std::function<QQuickItem *(QQuickItem *, const QString &)> key = [&](QQuickItem *from, const QString &k) -> QQuickItem * {
        for (QQuickItem *item : from->childItems()) {
            if (!item->isVisible())
                continue;
            if (item->property("modelData").toString() == k && item->property("modelData").typeId() == QMetaType::QString)
                return item;
            if (QQuickItem *hit = key(item, k))
                return hit;
        }
        return nullptr;
    };
    const auto type = [&](const QString &word) {
        QQuickItem *keys = find(u"screenKeyboard"_s);
        REQUIRE(keys);
        for (const QChar ch : word) {
            if (ch.isUpper() != keys->property("shifted").toBool())   // (a field's first letter is a capital already)
                tapItem(key(keys, u"shift"_s));
            INFO(QString(ch).toStdString());
            tapItem(key(keys, QString(ch).toLower()));
        }
    };
    const auto id = [&](int line) { return pos.lines().at(line).toMap()[u"id"_s].toLongLong(); };

    // The order rung in as any order; the order screen's Bags says how many to pack.
    for (const QString &item : {u"classic-burger"_s, u"water"_s, u"house-salad"_s, u"cheeseburger"_s})
        REQUIRE(pos.addItem(item));
    QTest::qWait(80);
    CHECK(text(u"who-bags"_s) == u"Bags (4 to pack)"_s);
    CHECK_FALSE(find(u"seatAdd"_s));   // no bag chips on the order screen
    tap(u"who-bags"_s);
    QTest::qWait(150);
    REQUIRE(find(u"bag0"_s));   // the screen's first box: what's in no bag
    CHECK_FALSE(find(u"bag1"_s));
    shot("bags-0-open");

    // The burger and the water: touched, then + New Bag with These.
    tap(u"bagItem-"_s + QString::number(id(0)));
    tap(u"bagItem-"_s + QString::number(id(1)));
    CHECK(text(u"bagNew"_s) == u"+ New Bag with These"_s);
    tap(u"bagNew"_s);
    CHECK(linesOf(pos) == QStringList{u"Classic Burger/1/1"_s, u"Water/1/1"_s, u"House Salad/0/1"_s, u"Cheeseburger/0/1"_s});
    REQUIRE(find(u"bag1"_s));
    CHECK(text(u"bagName1"_s) == u"Bag 1: touch to name"_s);

    // Its name, typed on the screen's keys; Save.
    tap(u"bagName1"_s);
    QTest::qWait(300);
    REQUIRE(find(u"bagNameField"_s));
    type(u"Sam 3B"_s.replace(u' ', QString()));   // (the keys' space is "space")
    CHECK(find(u"bagNameField"_s)->property("text").toString() == u"Sam3B"_s);
    shot("bags-1-naming");
    tap(u"bagNameSave"_s);
    QTest::qWait(150);
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap() == QVariantMap{{u"1"_s, u"Sam3B"_s}});
    CHECK(text(u"bagName1"_s) == u"Sam3B"_s);

    // Its break: Big Lunch. Everything in it is.
    tap(u"bag1Break2"_s);
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap() == QVariantMap{{u"1"_s, 2}});
    CHECK(linesOf(pos).mid(0, 2) == QStringList{u"Classic Burger/1/2"_s, u"Water/1/2"_s});

    // An empty bag, named with the keys' Enter, then the salad put in it.
    tap(u"bagNew"_s);
    REQUIRE(find(u"bag2"_s));
    tap(u"bagName2"_s);
    QTest::qWait(300);
    type(u"Mia"_s);
    tapItem(key(find(u"screenKeyboard"_s), u"enter"_s));
    QTest::qWait(150);
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap() == QVariantMap{{u"1"_s, u"Sam3B"_s}, {u"2"_s, u"Mia"_s}});
    tap(u"bagItem-"_s + QString::number(id(2)));
    tap(u"bag2Put"_s);
    CHECK(linesOf(pos).at(2) == u"House Salad/2/1"_s);

    // The cheeseburger into Sam's; then moved to Mia's after all.
    tap(u"bagItem-"_s + QString::number(id(3)));
    tap(u"bag1Put"_s);
    CHECK(linesOf(pos).at(3) == u"Cheeseburger/1/2"_s);
    tap(u"bagItem-"_s + QString::number(id(3)));
    tap(u"bag2Put"_s);
    CHECK(linesOf(pos).at(3) == u"Cheeseburger/2/1"_s);
    // The names held through it all.
    CHECK(pos.checkInfo()[u"seatNames"_s].toMap() == QVariantMap{{u"1"_s, u"Sam3B"_s}, {u"2"_s, u"Mia"_s}});
    shot("bags-2-packed");

    // Copy this Bag on Mia's (Little Lunch): Mia's Big Lunch bag, empty.
    CHECK(text(u"bag2Copy"_s) == u"Copy this Bag"_s);
    tap(u"bag2Copy"_s);
    REQUIRE(find(u"bag3"_s));
    CHECK(text(u"bagName3"_s) == u"Mia"_s);
    CHECK(pos.checkInfo()[u"seatBreaks"_s].toMap()[u"3"_s].toInt() == 2);
    REQUIRE(find(u"bag3Remove"_s));   // empty: it can go
    shot("bags-2b-copied");
    tap(u"bag3Remove"_s);
    CHECK_FALSE(find(u"bag3"_s));

    // Three sodas: two to Sam, one to Mia (how many?).
    tap(u"bagsDone"_s);
    QTest::qWait(150);
    CHECK_FALSE(find(u"bag0"_s));
    pos.setNextQuantity(3);
    REQUIRE(pos.addItem(u"soda"_s));
    QTest::qWait(80);
    CHECK(text(u"who-bags"_s) == u"Bags (3 to pack)"_s);
    tap(u"who-bags"_s);
    QTest::qWait(150);
    tap(u"bagItem-"_s + QString::number(id(4)));
    tap(u"bag1Put"_s);
    QTest::qWait(150);
    REQUIRE(find(u"bagHowMany-1"_s));
    shot("bags-3-how-many");
    tap(u"bagHowMany-2"_s);
    CHECK(linesOf(pos).mid(4) == QStringList{u"Soda/0/1"_s, u"Soda/1/2"_s});
    tap(u"bagItem-"_s + QString::number(id(4)));
    tap(u"bag2Put"_s);
    CHECK(linesOf(pos).at(4) == u"Soda/2/1"_s);
    QTest::qWait(80);
    shot("bags-4-done");
    tap(u"bagsDone"_s);
    QTest::qWait(150);
    CHECK(text(u"who-bags"_s) == u"Bags"_s);
}

TEST_CASE("Order screen: + Name typed and saved with a finger", "[tuckshop][ui][truck]")
{
    auto l = test::loadTestLayout();
    REQUIRE(l);
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    LayoutController c(*l);
    c.setMealPeriod(u"lunch"_s);
    c.setPos(&pos);
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 1920}, {u"height"_s, 1080},
                                 {u"touchKeyboard"_s, true}});
    engine.loadFromModule("ViewTouch", "Main");
    REQUIRE_FALSE(engine.rootObjects().isEmpty());
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    REQUIRE(window);
    REQUIRE(QTest::qWaitForWindowExposed(window));
    QTest::qWait(50);
    QQuickItem *root = window->contentItem();
    QPointingDevice *finger = QTest::createTouchDevice();
    const auto tapItem = [&](QQuickItem *item) {
        REQUIRE(item);
        const QPoint at = item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
        QTest::touchEvent(window, finger).press(0, at, window);
        QTest::qWait(30);
        QTest::touchEvent(window, finger).release(0, at, window);
        QTest::qWait(80);
    };
    const std::function<QQuickItem *(QQuickItem *, const QString &)> key = [&](QQuickItem *from, const QString &k) -> QQuickItem * {
        for (QQuickItem *item : from->childItems()) {
            if (!item->isVisible())
                continue;
            if (item->property("modelData").typeId() == QMetaType::QString && item->property("modelData").toString() == k)
                return item;
            if (QQuickItem *hit = key(item, k))
                return hit;
        }
        return nullptr;
    };
    const auto type = [&](const QString &word) {
        QQuickItem *keys = named(root, u"screenKeyboard"_s);
        REQUIRE(keys);
        for (const QChar ch : word) {
            if (ch.isUpper() != keys->property("shifted").toBool())
                tapItem(key(keys, u"shift"_s));
            tapItem(key(keys, QString(ch).toLower()));
        }
    };

    // An order, as at the counter: + Name, the name on the screen's keys, Save.
    REQUIRE(pos.addItem(u"soda"_s));
    QTest::qWait(80);
    tapItem(named(root, u"who-name"_s));
    QTest::qWait(300);
    REQUIRE(named(root, u"whoField"_s));
    type(u"Maria"_s);
    CHECK(named(root, u"whoField"_s)->property("text").toString() == u"Maria"_s);
    tapItem(named(root, u"whoSave"_s));
    QTest::qWait(150);
    CHECK(pos.checkInfo()[u"customer"_s].toMap()[u"name"_s].toString() == u"Maria"_s);
    CHECK(pos.checkInfo()[u"label"_s].toString() == u"#1 Maria"_s);

    // Again with the keys' Enter.
    tapItem(named(root, u"who-name"_s));
    QTest::qWait(300);
    REQUIRE(named(root, u"whoField"_s));
    type(u"Sam"_s);
    tapItem(key(named(root, u"screenKeyboard"_s), u"enter"_s));
    QTest::qWait(150);
    CHECK(pos.checkInfo()[u"customer"_s].toMap()[u"name"_s].toString() == u"Sam"_s);

    // And the pager's number.
    tapItem(named(root, u"who-pager"_s));
    QTest::qWait(300);
    REQUIRE(named(root, u"whoField"_s));
    named(root, u"whoField"_s)->setProperty("text", u"7"_s);
    tapItem(named(root, u"whoSave"_s));
    QTest::qWait(150);
    CHECK(pos.checkInfo()[u"pager"_s].toInt() == 7);
}

// ♥ Mine (what the one at the till rings up most) is a server's: in a
// tuckshop the volunteers ring up the children's orders, so it would only
// repeat Popular and take a category's place on the menu.
TEST_CASE("Tuckshop screen: no ♥ Mine or ★ Favorites on the menu", "[tuckshop][ui]")
{
    for (const bool tuckshop : {true, false}) {
        INFO((tuckshop ? "tuckshop" : "food truck"));
        auto l = test::loadTestLayout();
        REQUIRE(l);
        app::PosData d = tuckshopData();
        if (!tuckshop)
            d.settings.serviceMode = "foodTruck";
        app::PosShared shared(std::move(d), nullptr);
        app::PosService pos(&shared, u"Tuckshop"_s);
        LayoutController c(*l);
        c.setMealPeriod(u"lunch"_s);
        c.setPos(&pos);
        // Usuals enough for ♥ Mine anywhere else: four items, twice each.
        for (const char *i : {"classic-burger", "water", "soda", "fries", "draft-beer"}) {
            pos.setNextQuantity(2);
            REQUIRE(pos.addItem(QString::fromLatin1(i)));
            if (pos.choosingInfo()[u"active"_s].toBool()) {   // (an item's choices: the first of each)
                for (const QVariant &g : pos.choosingInfo()[u"groups"_s].toList())
                    if (!g.toMap()[u"done"_s].toBool())
                        pos.chooseOption(g.toMap()[u"id"_s].toString(), 0);
                pos.finishChoosing();
            }
        }
        REQUIRE(pos.myUsuals().size() >= 4);
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 1920}, {u"height"_s, 1080}});
        engine.loadFromModule("ViewTouch", "Main");
        REQUIRE_FALSE(engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        REQUIRE(window);
        REQUIRE(QTest::qWaitForWindowExposed(window));
        // The menu's widgets on the pages that have them.
        const std::function<QQuickItem *(QQuickItem *, const char *)> widget = [&](QQuickItem *from, const char *type) -> QQuickItem * {
            for (QQuickItem *item : from->childItems()) {
                if (item->isVisible() && QString::fromLatin1(item->metaObject()->className()).startsWith(QLatin1StringView(type)))
                    return item;
                if (QQuickItem *hit = widget(item, type))
                    return hit;
            }
            return nullptr;
        };
        int grids = 0, panels = 0;
        for (const layout::Page &p : c.activeLayout().pages) {
            const bool grid = std::ranges::any_of(p.zones, [](const layout::Zone &z) { return z.kind == u"menuGrid"; });
            const bool panel = std::ranges::any_of(p.zones, [](const layout::Zone &z) { return z.kind == u"menuCategories"; });
            if ((!grid && !panel) || !p.variantOf.isEmpty() || !c.showPage(p.id))
                continue;
            QTest::qWait(30);
            INFO(p.id.toStdString());
            if (QQuickItem *g = grid ? widget(window->contentItem(), "WidgetMenuGrid") : nullptr) {
                ++grids;
                CHECK(g->property("families").toStringList().contains(u"♥"_s) == !tuckshop);
                CHECK(g->property("families").toStringList().contains(u"★"_s) == !tuckshop);
            }
            if (QQuickItem *m = panel ? widget(window->contentItem(), "WidgetMenuCategories") : nullptr) {
                ++panels;
                const QVariantList shown = m->property("shown").toList();
                CHECK(std::ranges::any_of(shown, [](const QVariant &v) { return v.toMap()[u"id"_s].toString() == u"♥"_s; }) == !tuckshop);
            }
        }
        CHECK(grids > 0);
        CHECK(panels > 0);
    }
}

TEST_CASE("Tuckshop screen: a Mods tab, as legacy ViewTouch's Mods page", "[tuckshop][ui]")
{
    for (const bool tuckshop : {true, false}) {
        INFO((tuckshop ? "tuckshop" : "food truck"));
        auto l = test::loadTestLayout();
        REQUIRE(l);
        app::PosData d = tuckshopData();
        if (!tuckshop)
            d.settings.serviceMode = "foodTruck";
        // Mods: a category of modifier items only, last.
        d.settings.menuCategories = app::PosShared(app::PosData(d), nullptr).categories();
        d.settings.menuCategories.push_back({.id = "mods", .name = "Mods"});
        for (const char *name : {"Butter", "Tomato"}) {
            core::MenuItem m;
            m.id = std::string("mod-") + name;
            m.name = name;
            m.family = "mods";
            m.isModifier = true;
            m.printer = "kitchen";
            d.menu.push_back(m);
        }
        app::PosShared shared(std::move(d), nullptr);
        app::PosService pos(&shared, u"Tuckshop"_s);
        LayoutController c(*l);
        c.setMealPeriod(u"lunch"_s);
        c.setPos(&pos);

        const auto mods = [&] {
            for (const QVariant &v : pos.menuCategories())
                if (v.toMap()[u"id"_s] == u"mods"_s)
                    return v.toMap();
            return QVariantMap();
        }();
        CHECK(mods[u"modifiers"_s].toBool() == tuckshop);
        CHECK(mods[u"count"_s].toInt() == (tuckshop ? 2 : 0));   // elsewhere: no tab
        if (!tuckshop)
            continue;
        REQUIRE(pos.loginWithPin(u"1234"_s));   // (the menu's buttons are for someone logged in)

        // A page with the menu and a No button (its own, or its template's).
        QString page, no;
        const auto noOn = [&](const QString &id) {
            for (const layout::Page &p : c.activeLayout().pages)
                if (p.id == id)
                    for (const layout::Zone &z : p.zones)
                        for (const layout::Action &a : z.actions)
                            if (a.type() == u"qualifier" && a.str(u"qualifier") == u"no")
                                return z.id;
            return QString();
        };
        for (const layout::Page &p : c.activeLayout().pages) {
            if (!p.variantOf.isEmpty() || std::ranges::none_of(p.zones, [](const layout::Zone &z) {
                    return z.kind == u"menuGrid" && !z.props.value(u"popular"_s).toBool() && !z.props.value(u"search"_s).toBool()
                           && z.props.value(u"family"_s).toString().isEmpty(); }))
                continue;   // (the menu's page, not Popular's or Find's)
            no = noOn(p.id);
            if (no.isEmpty() && !p.templateId.isEmpty())
                no = noOn(p.templateId);
            if (!no.isEmpty()) {
                page = p.id;
                break;
            }
        }
        REQUIRE_FALSE(no.isEmpty());
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 1920}, {u"height"_s, 1080}});
        engine.loadFromModule("ViewTouch", "Main");
        REQUIRE_FALSE(engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        REQUIRE(window);
        REQUIRE(QTest::qWaitForWindowExposed(window));
        REQUIRE(c.showPage(page));

        // A sandwich-like item with choices, rung in (its choices done).
        REQUIRE(pos.addItem(u"classic-burger"_s));
        if (pos.choosingInfo()[u"active"_s].toBool()) {
            for (const QVariant &g : pos.choosingInfo()[u"groups"_s].toList())
                if (!g.toMap()[u"done"_s].toBool())
                    pos.chooseOption(g.toMap()[u"id"_s].toString(), 0);
            pos.finishChoosing();
        }
        REQUIRE(c.showPage(page));
        QTest::qWait(30);

        // The Mods tab shows its two modifiers.
        c.setMenuCategory(u"mods"_s);
        QTest::qWait(30);
        const std::function<QQuickItem *(QQuickItem *)> grid = [&](QQuickItem *from) -> QQuickItem * {
            for (QQuickItem *item : from->childItems()) {
                if (item->isVisible() && QString::fromLatin1(item->metaObject()->className()).startsWith(u"WidgetMenuGrid"_s)
                    && !item->property("popular").toBool() && !item->property("search").toBool())
                    return item;   // (the menu's, not Popular's)
                if (QQuickItem *hit = grid(item))
                    return hit;
            }
            return nullptr;
        };
        QQuickItem *g = grid(window->contentItem());
        REQUIRE(g);
        CHECK(g->property("families").toStringList().contains(u"mods"_s));
        QStringList names;
        for (const QVariant &v : g->property("shown").toList())
            names << v.toMap()[u"name"_s].toString();
        CHECK(names == QStringList{u"Butter"_s, u"Tomato"_s});

        // No on the Mods tab waits for a modifier there: no Choose page.
        c.activate(no);
        QTest::qWait(50);
        CHECK(pos.pendingQualifier() == u"no"_s);
        CHECK_FALSE(pos.choosingInfo()[u"active"_s].toBool());
        // Butter touched: "No Butter" on the burger, the qualifier used up.
        REQUIRE(pos.addItem(u"mod-Butter"_s));
        CHECK(pos.pendingQualifier().isEmpty());
        const QVariantMap last = pos.lines().last().toMap();
        CHECK(last[u"name"_s].toString().contains(u"Burger"_s));
        QStringList had;
        for (const QVariant &m : last[u"modifiers"_s].toList())
            had << m.toMap()[u"name"_s].toString();
        CHECK(had.contains(u"No Butter"_s));
        // Tomato, no qualifier: added as is.
        REQUIRE(pos.addItem(u"mod-Tomato"_s));
        had.clear();
        for (const QVariant &m : pos.lines().last().toMap()[u"modifiers"_s].toList())
            had << m.toMap()[u"name"_s].toString();
        CHECK(had.contains(u"Tomato"_s));

        // On another tab, No still opens the item's Choose page.
        c.setMenuCategory(QString());
        QTest::qWait(30);
        c.activate(no);
        QTest::qWait(100);
        CHECK(pos.choosingInfo()[u"active"_s].toBool());
    }
}

TEST_CASE("Tuckshop screen: the clock opens the Manager page", "[tuckshop][ui]")
{
    auto l = test::loadTestLayout();
    REQUIRE(l);
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    LayoutController c(*l);
    c.setMealPeriod(u"lunch"_s);
    c.setPos(&pos);
    REQUIRE(pos.loginWithPin(u"1234"_s));   // a manager on
    const layout::Page *t = c.activeLayout().page(u"order-template-truck"_s);   // the counter's top row
    REQUIRE(t);
    const layout::Zone *clock = t->zone(u"top-clock"_s);
    REQUIRE(clock);
    REQUIRE(clock->kind == u"clock");
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 1920}, {u"height"_s, 1080}});
    engine.loadFromModule("ViewTouch", "Main");
    REQUIRE_FALSE(engine.rootObjects().isEmpty());
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    REQUIRE(window);
    REQUIRE(QTest::qWaitForWindowExposed(window));
    REQUIRE(c.showPage(u"menu-all"_s));
    QTest::qWait(50);
    // A finger on the clock (the till is a touch screen; the canvas is the window here).
    const QPoint at(int(clock->rect.x() + clock->rect.width() / 2), int(clock->rect.y() + clock->rect.height() / 2));
    QPointingDevice *finger = QTest::createTouchDevice();
    QTest::touchEvent(window, finger).press(0, at, window);
    QTest::qWait(30);
    QTest::touchEvent(window, finger).release(0, at, window);
    QTest::qWait(100);
    CHECK(c.pageId() == u"manager"_s);
}

TEST_CASE("Store start: an empty quick check left open is discarded, End of Day isn't held up", "[tuckshop][day]")
{
    app::PosData d = tuckshopData();
    const auto check = [](std::int64_t id, core::CheckType type, bool withItem) {
        core::Check c;
        c.id = id;
        c.type = type;
        c.status = core::CheckStatus::Open;
        if (withItem) {
            core::OrderLine l;
            l.id = 1;
            l.name = "Water";
            c.lines.push_back(l);
        }
        return c;
    };
    d.openChecks.push_back(check(1, core::CheckType::Quick, false));    // left on a screen at a restart
    d.openChecks.push_back(check(2, core::CheckType::Quick, true));     // an order
    d.openChecks.push_back(check(3, core::CheckType::DineIn, false));   // guests seated, not ordered yet
    app::PosShared shared(std::move(d), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    CHECK(shared.open.size() == 2);
    CHECK_FALSE(shared.open.contains(1));
    CHECK(shared.open.contains(2));
    CHECK(shared.open.contains(3));
    CHECK(pos.dayInfo()[u"blockers"_s].toStringList().contains(u"2 checks are still open"_s));
}

TEST_CASE("An empty order isn't left open when another order is opened", "[tuckshop][day]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    REQUIRE(pos.addItem(u"soda"_s));   // #1, something on it
    const qint64 first = pos.checkInfo()[u"id"_s].toLongLong();
    pos.releaseCheck();
    REQUIRE(pos.startCheck(core::CheckType::Quick));   // the next order, nothing on it yet
    const qint64 empty = pos.checkInfo()[u"id"_s].toLongLong();
    REQUIRE(shared.open.contains(empty));
    REQUIRE(pos.openCheck(first));   // Orders → #1
    CHECK_FALSE(shared.open.contains(empty));
    CHECK(shared.open.contains(first));
    // Starting another order from #1 leaves #1 alone (it has an item).
    REQUIRE(pos.startCheck(core::CheckType::Quick));
    CHECK(shared.open.contains(first));
}

TEST_CASE("Void on an empty order clears it", "[tuckshop][day]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    REQUIRE(pos.startCheck(core::CheckType::Quick));
    const qint64 empty = pos.checkInfo()[u"id"_s].toLongLong();
    QStringList notices;
    QObject::connect(&pos, &app::PosService::notice, [&](const QString &n) { notices << n; });
    CHECK(pos.voidItem());
    CHECK_FALSE(shared.open.contains(empty));
    CHECK(notices.join(u'|').contains(u"cleared"_s));
    // The screen takes the next order.
    REQUIRE(pos.addItem(u"soda"_s));
    // An order with something on it: Void voids the item, the order stays.
    const qint64 next = pos.checkInfo()[u"id"_s].toLongLong();
    pos.voidItem();
    CHECK(shared.open.contains(next));
}

TEST_CASE("End of Day clears empty orders; one on another screen still holds it up", "[tuckshop][day]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    app::PosService office(&shared, u"Office"_s);
    REQUIRE(pos.loginWithPin(u"1234"_s));
    // An empty order nobody has on a screen any more (#11 on 30 Nov 2026).
    core::Check left;
    left.id = ++shared.lastCheckId;
    left.type = core::CheckType::Quick;
    left.status = core::CheckStatus::Open;
    const qint64 lost = left.id;
    shared.open.emplace(lost, left);
    REQUIRE(pos.startCheck(core::CheckType::Quick));
    const qint64 mine = pos.checkInfo()[u"id"_s].toLongLong();   // this screen's, empty too
    REQUIRE(office.loginWithPin(u"1234"_s));
    REQUIRE(office.startCheck(core::CheckType::Quick));   // another screen's
    const qint64 theirs = office.checkInfo()[u"id"_s].toLongLong();

    CHECK(pos.dayInfo()[u"blockers"_s].toStringList().contains(u"1 check is still open"_s));
    CHECK_FALSE(pos.endOfDay());
    CHECK_FALSE(shared.open.contains(lost));
    CHECK_FALSE(shared.open.contains(mine));
    CHECK(shared.open.contains(theirs));

    office.releaseCheck();
    CHECK(pos.dayInfo()[u"blockers"_s].toStringList().isEmpty());
    CHECK(pos.endOfDay());
}

TEST_CASE("Tuckshop screen: an 8-inch tablet (Tab M8, 853 x 493), a line chosen", "[tuckshop][ui]")
{
    auto l = test::loadTestLayout();
    REQUIRE(l);
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService pos(&shared, u"Tuckshop"_s);
    LayoutController c(*l);
    c.setMealPeriod(u"lunch"_s);
    c.setPos(&pos);
    c.setAutoFormFactor(true);
    c.setFormFactorOverride(u"standard"_s);   // Manager -> Terminals: Standard pages
    REQUIRE(pos.addItem(u"water"_s));
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, 853}, {u"height"_s, 493}});   // 800 less Android's bars, at 1.5
    engine.loadFromModule("ViewTouch", "Main");
    REQUIRE_FALSE(engine.rootObjects().isEmpty());
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    REQUIRE(window);
    REQUIRE(QTest::qWaitForWindowExposed(window));
    REQUIRE(c.showPage(u"menu-all"_s));
    QTest::qWait(150);
    QQuickItem *root = window->contentItem();
    if (const QString dir = qEnvironmentVariable("VTM_SHOTS"); !dir.isEmpty())
        window->grabWindow().save(dir + u"/tablet-m8.png"_s);
    // The chosen line's price and its Again key inside the check.
    QQuickItem *again = named(root, u"lineAgain"_s);
    REQUIRE(again);
    QQuickItem *list = again;
    while (list && !list->inherits("QQuickListView"))
        list = list->parentItem();
    REQUIRE(list);
    const QRectF inside = list->mapRectToScene(QRectF(0, 0, list->width(), list->height()));
    CHECK(inside.contains(again->mapRectToScene(QRectF(0, 0, again->width(), again->height()))));
    const QString price = pos.lines().first().toMap()[u"price"_s].toString();
    std::function<QQuickItem *(QQuickItem *)> priceText = [&](QQuickItem *from) -> QQuickItem * {
        for (QQuickItem *i : from->childItems()) {
            if (i->isVisible() && i->property("text").toString() == price)
                return i;
            if (QQuickItem *hit = priceText(i))
                return hit;
        }
        return nullptr;
    };
    QQuickItem *p = priceText(list);
    REQUIRE(p);
    CHECK(inside.contains(p->mapRectToScene(QRectF(0, 0, p->implicitWidth(), p->height()))));
    // The whole check shows: not folded to one line under Whole Check, as on a phone.
    CHECK_FALSE(named(root, u"wholeCheckKey"_s));
    // Nobody clocked in: no "since" with nothing after it.
    std::function<void(QQuickItem *)> noBareSince = [&](QQuickItem *from) {
        for (QQuickItem *i : from->childItems()) {
            const QString t = i->property("text").toString();
            if (i->isVisible() && !t.isEmpty()) {
                INFO(t.toStdString());
                CHECK_FALSE(t.trimmed().endsWith(u"since"_s));
            }
            noBareSince(i);
        }
    };
    noBareSince(root);
}

TEST_CASE("Tuckshop kiosk: a bag for each child and break, the order called by number", "[tuckshop][kiosk]")
{
    app::PosShared shared(tuckshopData(), nullptr);
    app::PosService k(&shared, u"Kiosk"_s);
    REQUIRE(k.loginWithPin(u"1234"_s));
    REQUIRE(k.setSelfOrder(true));
    CHECK(k.selfOrderInfo()[u"tuckshop"_s].toBool());
    CHECK(k.selfOrderInfo()[u"breaks"_s].toStringList() == QStringList{u"Little Lunch"_s, u"Big Lunch"_s});
    // The kiosk's categories: the store's names, in its order (not "Cold-items").
    {
        QStringList want;
        for (const core::MenuCategory &cat : shared.settings.menuCategories)
            if (std::ranges::any_of(shared.menu, [&](const core::MenuItem &m) { return m.family == cat.id && !m.isModifier && !m.kioskHide; }))
                want << QString::fromStdString(cat.name.empty() ? cat.id : cat.name);
        const QStringList got = k.kioskMenu()[u"families"_s].toStringList();
        REQUIRE(want.size() > 1);
        CHECK(got.mid(0, want.size()) == want);
    }

    const int emmaLittle = k.kioskBag(u"Emma"_s, 1);   // starts the order
    REQUIRE(emmaLittle > 0);
    REQUIRE(k.kioskAdd(u"water"_s));
    REQUIRE(k.kioskAdd(u"soda"_s));
    const int emmaBig = k.kioskBag(u"Emma"_s, 2);
    REQUIRE(emmaBig > emmaLittle);
    REQUIRE(k.kioskAdd(u"water"_s));
    const int jack = k.kioskBag(u"Jack"_s, 1);
    REQUIRE(jack > emmaBig);
    REQUIRE(k.kioskAdd(u"soda"_s));
    CHECK(k.kioskBag(u"emma"_s, 1) == emmaLittle);   // the same child and break: that bag again
    REQUIRE(k.kioskAdd(u"water"_s));
    const int empty = k.kioskBag(u"Sam"_s, 2);   // started, nothing put in it
    REQUIRE(empty > jack);
    REQUIRE(k.kioskPickBag(jack));
    CHECK(k.selfOrderInfo()[u"bag"_s].toInt() == jack);

    const QVariantList bags = k.selfOrderInfo()[u"bags"_s].toList();
    REQUIRE(bags.size() == 4);
    CHECK(bags[0].toMap()[u"name"_s] == u"Emma"_s);
    CHECK(bags[0].toMap()[u"breakName"_s] == u"Little Lunch"_s);
    CHECK(bags[0].toMap()[u"items"_s].toInt() == 3);
    CHECK(bags[1].toMap()[u"breakName"_s] == u"Big Lunch"_s);

    const std::int64_t id = k.currentCheck()->id;
    REQUIRE(k.kioskFinish({}));   // no name asked: the children's are on the bags
    const core::Check &c = shared.open.at(id);
    CHECK(c.kiosk);
    CHECK(c.customer.name == "Emma, Jack");
    CHECK_FALSE(c.seatNames.contains(empty));   // the empty bag went
    CHECK(c.seatName(emmaLittle) == "Emma");
    CHECK(c.seatCourse(emmaBig) == 2);
    QStringList got;
    for (const core::OrderLine &l : c.lines)
        got << u"%1/%2/%3"_s.arg(QString::fromStdString(l.itemId)).arg(l.seat).arg(l.course);
    CHECK(got == QStringList{u"water/%1/1"_s.arg(emmaLittle), u"soda/%1/1"_s.arg(emmaLittle), u"water/%1/2"_s.arg(emmaBig),
                             u"soda/%1/1"_s.arg(jack), u"water/%1/1"_s.arg(emmaLittle)});
    // Their slip: each bag under whose it is and its break.
    print::TicketContext ctx{shared.settings, [](std::int64_t) { return std::string("Dec 5, 2026 8:30 AM"); },
                             [](std::int64_t) { return std::string("8:30 AM"); }, 0, nullptr};
    const std::string slip = print::renderText(print::orderSlip(c, false, ctx), 42);
    INFO(slip);
    const auto at = [&](const char *t) { return slip.find(t); };
    REQUIRE(at("Emma - Little Lunch") != std::string::npos);
    REQUIRE(at("Emma - Big Lunch") != std::string::npos);
    REQUIRE(at("Jack - Little Lunch") != std::string::npos);
    CHECK(at("Emma - Little Lunch") < at("Emma - Big Lunch"));
    CHECK(at("Emma - Big Lunch") < at("Jack - Little Lunch"));
    CHECK(slip.find("Sam") == std::string::npos);
}

TEST_CASE("Tuckshop kiosk screen: who the bag is for, which break, then the menu", "[tuckshop][kiosk][ui]")
{
    for (const QSize size : {QSize(1280, 800), QSize(1080, 1920)}) {
        INFO(size.width() << "x" << size.height());
        auto l = test::loadTestLayout();
        REQUIRE(l);
        app::PosShared shared(tuckshopData(), nullptr);
        app::PosService pos(&shared, u"Kiosk"_s);
        LayoutController c(*l);
        c.setPos(&pos);
        REQUIRE(pos.loginWithPin(u"1234"_s));
        REQUIRE(pos.setSelfOrder(true));
        QQmlApplicationEngine engine;
        engine.setInitialProperties({{u"controller"_s, QVariant::fromValue(&c)}, {u"width"_s, size.width()}, {u"height"_s, size.height()}});
        engine.loadFromModule("ViewTouch", "Main");
        REQUIRE_FALSE(engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        REQUIRE(window);
        REQUIRE(QTest::qWaitForWindowExposed(window));
        QTest::qWait(100);
        CHECK(c.systemBarsHidden());   // a tablet's status bar and buttons hidden while the kiosk shows
        QQuickItem *root = window->contentItem();
        const QString dir = qEnvironmentVariable("VTM_SHOTS");
        const auto shot = [&](const QString &name) {
            if (!dir.isEmpty())
                window->grabWindow().save(u"%1/kiosk-%2-%3.png"_s.arg(dir).arg(size.width()).arg(name));
        };
        const auto tap = [&](const QString &name) {
            QQuickItem *i = named(root, name);
            INFO(name.toStdString());
            REQUIRE(i);
            const QPointF at = i->mapToScene(QPointF(i->width() / 2, i->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, {}, at.toPoint());
            QTest::qWait(80);
        };
        tap(u"kioskAttract"_s);
        QQuickItem *name = named(root, u"kioskBagName"_s);
        REQUIRE(name);
        CHECK_FALSE(named(root, u"kioskForHere"_s));   // no For Here / To Go
        name->setProperty("text", u"Emma"_s);
        QTest::qWait(50);
        shot(u"who"_s);
        tap(u"kioskBreak-1"_s);
        REQUIRE(pos.currentCheck());
        CHECK(pos.selfOrderInfo()[u"bag"_s].toInt() > 0);
        REQUIRE(pos.kioskAdd(u"water"_s));
        QTest::qWait(80);
        if (size.width() > size.height()) {   // landscape: the bags beside the menu
            CHECK(named(root, u"kioskOtherBreak"_s));
        } else {   // portrait: in the order sheet
            tap(u"kioskOrderBar"_s);
        }
        shot(u"order"_s);
        tap(u"kioskOtherBreak"_s);   // + Big Lunch for Emma
        REQUIRE(pos.selfOrderInfo()[u"bags"_s].toList().size() == 2);
        CHECK(pos.selfOrderInfo()[u"bags"_s].toList()[1].toMap()[u"breakName"_s] == u"Big Lunch"_s);
        CHECK_FALSE(named(root, u"kioskOtherBreak"_s));   // both breaks have a bag
        REQUIRE(pos.kioskAdd(u"water"_s));
        QTest::qWait(80);
        shot(u"two-bags"_s);
        tap(u"kioskReview"_s);
        CHECK_FALSE(named(root, u"kioskName"_s));   // no name to type
        shot(u"review"_s);
        tap(u"kioskPlace"_s);
        CHECK_FALSE(pos.currentCheck());
        CHECK(pos.selfOrderInfo()[u"lastOrder"_s].toMap()[u"name"_s] == u"Emma"_s);
        shot(u"done"_s);
        REQUIRE(pos.leaveSelfOrder(u"1234"_s));
        QTest::qWait(80);
        CHECK_FALSE(c.systemBarsHidden());   // back for the staff screens
    }
}
