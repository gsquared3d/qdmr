#include "anytone_preserve_test.hh"
#include "anytone_preserve.hh"
#include "anytone_writeall.hh"
#include "anytone_codeplug.hh"
#include "d868uv_codeplug.hh"
#include "d878uv_codeplug.hh"
#include "d878uv2_codeplug.hh"
#include "d578uv_codeplug.hh"
#include "d168uv_codeplug.hh"
#include "config.hh"
#include "errorstack.hh"
#include <QTest>
#include <QFile>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QMap>
#include <algorithm>
#include <memory>

typedef AnytonePreservingWrite APW;

static AnytoneCodeplug *makeCodeplug(const QString &key) {
  if ("d868uve" == key) return new D868UVCodeplug();
  if ("d878uv" == key)  return new D878UVCodeplug();
  if ("d878uv2" == key) return new D878UV2Codeplug();
  if ("d578uv" == key)  return new D578UVCodeplug();
  if ("d168uv" == key)  return new D168UVCodeplug();
  return nullptr;
}

static void radios() {
  QTest::addColumn<QString>("radio");
  for (const char *r : {"d868uve", "d878uv", "d878uv2", "d578uv", "d168uv"})
    QTest::newRow(r) << QString(r);
}

/** A simulated radio: blocks from @c mem, anything else reads as 0x00. */
static APW::Reader simulatedRadio(const APW::Memory &mem) {
  return [mem](unsigned addr, uint8_t *dst, unsigned size, const ErrorStack &) -> bool {
    for (unsigned off=0; off<size; off+=APW::BlockSize) {
      auto it = mem.constFind(addr+off);
      if (it == mem.cend()) memset(dst+off, 0, APW::BlockSize);
      else memcpy(dst+off, it->constData(), APW::BlockSize);
    }
    return true;
  };
}

/** Builds the simulated radio's memory: the test codeplug encoded from scratch. */
static bool makeRadio(AnytoneCodeplug &cp, APW::Memory &mem, QString &msg) {
  ErrorStack err;
  Config config;
  if (! config.readYAML(":/data/anytone_preserve_test.yaml", err)) { msg = err.format(); return false; }
  Config *in = cp.preprocess(&config, err);
  if (! in) { msg = err.format(); return false; }
  Codeplug::Flags flags; flags.setUpdateCodeplug(false);
  bool ok = cp.encode(in, flags, err);
  delete in;
  if (! ok) { msg = err.format(); return false; }
  mem.clear();
  cp.image(0).sort();
  for (int n=0; n<cp.image(0).numElements(); n++) {
    unsigned addr = cp.image(0).element(n).address();
    unsigned size = cp.image(0).element(n).data().size();
    for (unsigned off=0; off<size; off+=APW::BlockSize)
      mem[addr+off] = QByteArray(reinterpret_cast<const char *>(cp.data(addr)+off), APW::BlockSize);
  }
  return true;
}

/** Plans a write of the YAML text @c yaml onto @c mem; returns the plan and the radio's
 * current set-up (as YAML text) before the write. */
static bool planYAML(AnytoneCodeplug &cp, const APW::Memory &mem, const QString &yaml,
                     APW::Plan &plan, QString &current, QString &msg) {
  QTemporaryDir tmp;
  QString in = tmp.filePath("edited.yaml"), cur = tmp.filePath("current.yaml");
  { QFile f(in); f.open(QIODevice::WriteOnly); f.write(yaml.toUtf8()); }
  ErrorStack err;
  Config config;
  if (! config.readYAML(in, err)) { msg = "read edited: " + err.format(); return false; }
  Config *pre = cp.preprocess(&config, err);
  if (! pre) { msg = err.format(); return false; }
  Codeplug::Flags flags;
  APW::Stats stats;
  bool ok = APW::plan(cp, simulatedRadio(mem), pre, flags, plan, stats, cur, nullptr, err);
  delete pre;
  if (! ok) { msg = err.format(); return false; }
  QFile f(cur); f.open(QIODevice::ReadOnly); current = QString::fromUtf8(f.readAll());
  return true;
}

/** Reads what the radio holds now (C0 as YAML), by planning a write of the least set-up there is.
 * It gives its places, so that it is never refused as an old file (TD-010). */
static bool readRadio(AnytoneCodeplug &cp, const APW::Memory &mem, QString &yaml, QString &msg) {
  APW::Plan plan;
  return planYAML(cp, mem,
                  "version: 0.9.0\nsettings: {defaultID: id1}\n"
                  "radioIDs:\n  - dmr: {id: id1, name: ID, number: 1}\n"
                  "channels:\n  - fm: {id: ch1, name: A, rxFrequency: 145.5 MHz, "
                  "txFrequency: 145.5 MHz, anytone: {memorySlot: 0}}\n"
                  "zones:\n  - {id: zone1, name: Z, A: [ch1], B: [], anytone: {memorySlot: 0}}\n",
                  plan, yaml, msg);
}

/** Planned blocks whose content changes (padding blocks are written as the radio has them). */
static int changed(const APW::Plan &plan) {
  int n = 0;
  for (auto it=plan.cbegin(); it!=plan.cend(); it++) if (it->before != it->after) n++;
  return n;
}

static APW::Memory apply(const APW::Memory &mem, const APW::Plan &plan) {
  APW::Memory out(mem);
  for (auto it=plan.cbegin(); it!=plan.cend(); it++) out[it.key()] = it->after;
  return out;
}

static bool load(const QString &yaml, Config &config, QString &msg) {
  QTemporaryDir tmp; QString fn = tmp.filePath("c.yaml");
  { QFile f(fn); f.open(QIODevice::WriteOnly); f.write(yaml.toUtf8()); }
  ErrorStack err;
  if (! config.readYAML(fn, err)) { msg = err.format(); return false; }
  return true;
}

/** Everything about the digital channels that D-112 says must never change. */
static QStringList digitalFingerprint(const Config &c) {
  QStringList out;
  for (int i=0; i<c.channelList()->count(); i++) {
    Channel *ch = c.channelList()->channel(i);
    if (! ch->is<DMRChannel>()) continue;
    DMRChannel *d = ch->as<DMRChannel>();
    out << QString("%1|%2|%3|%4|%5|%6|slot %7").arg(d->name(), d->rxFrequency().format(),
          d->txFrequency().format()).arg(d->colorCode()).arg(int(d->timeSlot()))
          .arg(int(d->admit())).arg(AnytoneCodeplug::channelSlot(d));
  }
  return out;
}

/** Zone members (names, in order), leaving out the named channels. */
static QStringList zoneFingerprint(const Config &c, const QStringList &skip=QStringList()) {
  QStringList out;
  for (int z=0; z<c.zones()->count(); z++) {
    Zone *zone = c.zones()->zone(z);
    QStringList a, b;
    for (int i=0; i<zone->A()->count(); i++) {
      QString n = zone->A()->get(i)->name(); if (! skip.contains(n)) a << n; }
    for (int i=0; i<zone->B()->count(); i++) {
      QString n = zone->B()->get(i)->name(); if (! skip.contains(n)) b << n; }
    out << zone->name() + " A: " + a.join(", ") + " B: " + b.join(", ");
  }
  return out;
}

static Channel *byName(const Config &c, const QString &name) {
  for (int i=0; i<c.channelList()->count(); i++)
    if (c.channelList()->channel(i)->name() == name) return c.channelList()->channel(i);
  return nullptr;
}


AnytonePreserveTest::AnytonePreserveTest(QObject *parent) : QObject(parent) { }

void AnytonePreserveTest::testNoEditWritesNothing_data() { radios(); }
void AnytonePreserveTest::testNoEditWritesNothing() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  APW::Plan plan; QString again;
  QVERIFY2(planYAML(*cp, mem, c0, plan, again, msg), qPrintable(msg));
  QCOMPARE(changed(plan), 0);
  QCOMPARE(plan.size(), 0); // nothing changed, so no area is padded either
}

void AnytonePreserveTest::testAnalogEditLeavesDigitalAlone_data() { radios(); }
void AnytonePreserveTest::testAnalogEditLeavesDigitalAlone() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));

  // Edit: FM B 145.6125 -> 145.6375 MHz (receive and transmit)
  QString edited = c0;
  QCOMPARE(edited.count("145.6125 MHz"), 2);
  edited.replace("145.6125 MHz", "145.6375 MHz");
  APW::Plan plan; QString cur;
  QVERIFY2(planYAML(*cp, mem, edited, plan, cur, msg), qPrintable(msg));
  QVERIFY2((changed(plan) >= 1) && (changed(plan) <= 2),
           qPrintable(QString("expected 1-2 changed blocks, got %1").arg(changed(plan))));
  // Whole-area padding: more blocks written, but only with the radio's own bytes.
  QVERIFY(plan.size() > changed(plan));
  for (auto it=plan.cbegin(); it!=plan.cend(); it++)
    if (it->before == it->after)
      QCOMPARE(it->after, mem.value(it.key(), QByteArray(APW::BlockSize, 0)));

  // What the radio holds afterwards
  APW::Memory after = apply(mem, plan);
  QString c2;
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  Config before, now;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  QVERIFY(byName(now, "FM B"));
  QCOMPARE(byName(now, "FM B")->rxFrequency(), Frequency::fromMHz(145.6375));
  QCOMPARE(byName(now, "FM B")->txFrequency(), Frequency::fromMHz(145.6375));
  QCOMPARE(byName(now, "FM A")->rxFrequency(), byName(before, "FM A")->rxFrequency());
  QCOMPARE(digitalFingerprint(now), digitalFingerprint(before));
  QCOMPARE(zoneFingerprint(now), zoneFingerprint(before));

  // Idempotent: writing the same edit again changes nothing.
  APW::Plan again;
  QVERIFY2(planYAML(*cp, after, edited, again, cur, msg), qPrintable(msg));
  QCOMPARE(again.size(), 0);
}

void AnytonePreserveTest::testAddAnalogChannelLeavesDigitalAlone_data() { radios(); }
void AnytonePreserveTest::testAddAnalogChannelLeavesDigitalAlone() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));

  // Add an FM channel "FM NEW" and append it to the first zone's A list.
  QString edited = c0;
  int z = edited.indexOf("\nzones:");
  QVERIFY(z > 0);
  edited.insert(z+1, QString("  - fm:\n      id: chnew\n      name: FM NEW\n      rxFrequency: 146.52 MHz\n"
                             "      txFrequency: 146.52 MHz\n      bandwidth: Narrow\n      power: High\n"));
  QRegularExpression firstA("(\n    A: \\[[^\\]\n]*)\\]");
  QRegularExpressionMatch m = firstA.match(edited, edited.indexOf("\nzones:"));
  QVERIFY2(m.hasMatch(), "zone A list not found");
  edited.replace(m.capturedStart(0), m.capturedLength(0), m.captured(1) + ", chnew]");

  APW::Plan plan; QString cur;
  QVERIFY2(planYAML(*cp, mem, edited, plan, cur, msg), qPrintable(msg));
  QVERIFY(changed(plan) >= 1);

  APW::Memory after = apply(mem, plan);
  QString c2;
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  Config before, now;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  QVERIFY2(byName(now, "FM NEW"), "new channel missing after write");
  QCOMPARE(digitalFingerprint(now), digitalFingerprint(before));
  QCOMPARE(zoneFingerprint(now, {"FM NEW"}), zoneFingerprint(before));
  QCOMPARE(now.channelList()->count(), before.channelList()->count()+1);
}

/** Zone names in the order of their places in the radio's zone list, with their places. */
static QStringList zonePlaces(const Config &c) {
  QStringList out;
  for (int z=0; z<c.zones()->count(); z++)
    out << QString("%1@%2").arg(c.zones()->zone(z)->name()).arg(AnytoneCodeplug::zoneSlot(c.zones()->zone(z)));
  return out;
}

/** Appends an FM channel and a zone holding it to a set-up given as YAML text. */
static bool addChannelAndZone(QString &yaml, const QString &chId, const QString &chName,
                              const QString &zoneName) {
  int z = yaml.indexOf("\nzones:");
  if (z < 0) return false;
  yaml.insert(z+1, QString("  - fm:\n      id: %1\n      name: %2\n      rxFrequency: 146.52 MHz\n"
                           "      txFrequency: 146.52 MHz\n      bandwidth: Wide\n      power: Low\n")
              .arg(chId, chName));
  z = yaml.indexOf("\nzones:");
  int end = yaml.indexOf(QRegularExpression("\n[a-zA-Z]"), z+1);
  if (end < 0) end = yaml.size();
  yaml.insert(end, QString("\n  - id: znew_%1\n    name: %2\n    A: [%1]\n    B: []").arg(chId, zoneName));
  return true;
}

void AnytonePreserveTest::testZonesKeepTheirPlaces_data() { radios(); }
void AnytonePreserveTest::testZonesKeepTheirPlaces() {
  // W-06 case 3: a radio whose zone list has a gap. qdmr used to close the gap, so a new zone
  // was written over the zone after it. Zones must keep their places; new ones fill the gap.
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config before;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  QVERIFY(before.zones()->count() >= 2);
  QStringList places0 = zonePlaces(before);
  for (int z=0; z<before.zones()->count(); z++)
    QVERIFY(AnytoneCodeplug::zoneSlot(before.zones()->zone(z)) >= 0); // every zone has a place

  // 1. Make a gap: remove the first zone. The others must stay where they are.
  QString gap = c0;
  QRegularExpression firstZone("\n  - id: [^\n]+\n    name: [^\n]+\n(    [^\n]*\n)*?(?=  - id: |[a-zA-Z])");
  int zs = gap.indexOf("\nzones:");
  QRegularExpressionMatch m = firstZone.match(gap, zs+7);
  QVERIFY2(m.hasMatch() && (m.capturedStart(0) == zs+7), "first zone not found");
  QString removed = before.zones()->zone(0)->name();
  QRegularExpression idRe("\n  - id: ([^\n]+)\n");
  QString zid = idRe.match(m.captured(0)).captured(1).trimmed();
  QVERIFY(! zid.isEmpty());
  gap.remove(m.capturedStart(0)+1, m.capturedLength(0)-1);
  // Settings may point at the removed zone (e.g. the zone shown on start-up): drop those lines.
  gap.remove(QRegularExpression(QString("\n[ ]+[A-Za-z]+: %1(?=\n)").arg(QRegularExpression::escape(zid))));
  APW::Plan plan; QString cur;
  QVERIFY2(planYAML(*cp, mem, gap, plan, cur, msg), qPrintable(msg));
  APW::Memory holed = apply(mem, plan);
  QString c1;
  QVERIFY2(readRadio(*cp, holed, c1, msg), qPrintable(msg));
  Config mid;
  QVERIFY2(load(c1, mid, msg), qPrintable(msg));
  QStringList expect = places0.mid(1);
  QCOMPARE(zonePlaces(mid), expect);

  // 2. Add a channel and a new zone holding it: the zone takes the free place 0, nothing moves.
  QString added = c1;
  QVERIFY(addChannelAndZone(added, "chw06", "W06 NEW", "NEW CHANNELS"));
  APW::Plan plan2;
  QVERIFY2(planYAML(*cp, holed, added, plan2, cur, msg), qPrintable(msg));
  APW::Memory after = apply(holed, plan2);
  QString c2;
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  Config now;
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  // The first zone used place 0 (and place 1 for its B half, if it had one); the new zone
  // takes place 0 and every other zone stays where it was.
  QCOMPARE(zonePlaces(now), QStringList({"NEW CHANNELS@0"}) + expect);
  QVERIFY2(byName(now, "W06 NEW"), "new channel not in the radio (slot not marked in use)");
  QCOMPARE(zoneFingerprint(now, {"W06 NEW"}).mid(1), zoneFingerprint(mid));
  QCOMPARE(digitalFingerprint(now), digitalFingerprint(before));
  Q_UNUSED(removed);

  // Idempotent.
  APW::Plan again;
  QVERIFY2(planYAML(*cp, after, added, again, cur, msg), qPrintable(msg));
  QCOMPARE(again.size(), 0);
}

void AnytonePreserveTest::testAPRSOnlyChannelTakesNoSlot_data() { radios(); }
void AnytonePreserveTest::testAPRSOnlyChannelTakesNoSlot() {
  // W-06 case 3: when the radio's FM APRS frequency matches no channel, decoding creates an
  // "APRS Channel" that has no slot and is in no zone. It used to take the radio's lowest free
  // slot on every write, so a new channel pushed it into another free slot, written as a real
  // channel, and the new channel's slot was never marked in use.
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  QFile tf(":/data/anytone_preserve_test.yaml"); tf.open(QIODevice::ReadOnly);
  QString base = QString::fromUtf8(tf.readAll());
  base.replace("\r\n", "\n"); // a Windows checkout may give the test file CRLF line ends
  // An FM APRS system whose revert channel is in no zone (so the radio holds it only in its
  // APRS settings).
  int cs = base.indexOf("\nchannels:");
  QVERIFY(cs >= 0);
  int z = base.indexOf(QRegularExpression("\n[a-zA-Z]"), cs+1);
  QVERIFY(z > 0);
  base.insert(z+1, "  - fm:\n      id: aprsch\n      name: APRS TX\n      rxFrequency: 144.39 MHz\n"
                   "      txFrequency: 144.39 MHz\n      bandwidth: Wide\n      power: Low\n");
  int p = base.indexOf("\npositioning:");
  QVERIFY(p > 0);
  base.insert(p+14, "  - aprs:\n      id: fmaprs\n      name: APRS APAT81\n      period: 300\n"
                    "      revert: aprsch\n      icon: Jogger\n      message: test\n"
                    "      destination: APAT81-0\n      source: DM3MAT-7\n      path: [WIDE1-1, WIDE2-1]\n");
  ErrorStack err; Config config;
  QTemporaryDir tmp; QString fn = tmp.filePath("b.yaml");
  { QFile f(fn); f.open(QIODevice::WriteOnly); f.write(base.toUtf8()); }
  QVERIFY2(config.readYAML(fn, err), qPrintable(err.format()));
  Config *in = cp->preprocess(&config, err);
  QVERIFY2(in, qPrintable(err.format()));
  Codeplug::Flags flags; flags.setUpdateCodeplug(false);
  QVERIFY2(cp->encode(in, flags, err), qPrintable(err.format()));
  delete in;
  APW::Memory mem;
  cp->image(0).sort();
  for (int n=0; n<cp->image(0).numElements(); n++) {
    unsigned addr = cp->image(0).element(n).address();
    unsigned size = cp->image(0).element(n).data().size();
    for (unsigned off=0; off<size; off+=APW::BlockSize)
      mem[addr+off] = QByteArray(reinterpret_cast<const char *>(cp->data(addr)+off), APW::BlockSize);
  }

  QString msg, c0; APW::Plan plan0;
  QVERIFY2(planYAML(*cp, mem, base, plan0, c0, msg), qPrintable(msg));
  Config before;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  int nBefore = before.channelList()->count();

  // An unedited write changes nothing.
  APW::Plan none; QString cur;
  QVERIFY2(planYAML(*cp, mem, c0, none, cur, msg), qPrintable(msg));
  QCOMPARE(none.size(), 0);

  // Add a channel in a zone.
  QString added = c0;
  QVERIFY(addChannelAndZone(added, "chw06", "W06 NEW", "NEW CHANNELS"));
  APW::Plan plan;
  QVERIFY2(planYAML(*cp, mem, added, plan, cur, msg), qPrintable(msg));
  APW::Memory after = apply(mem, plan);
  QString c2;
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  Config now;
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  QVERIFY2(byName(now, "W06 NEW"), "new channel not in the radio (slot not marked in use)");
  QVERIFY(AnytoneCodeplug::channelSlot(byName(now, "W06 NEW")) >= 0);
  // Exactly one channel more: no APRS channel written into a free slot.
  QCOMPARE(now.channelList()->count(), nBefore+1);
  for (int i=0; i<now.channelList()->count(); i++) {
    Channel *ch = now.channelList()->channel(i);
    if (ch->name() == "APRS TX")
      QCOMPARE(AnytoneCodeplug::channelSlot(ch), -1);
  }
}

void AnytonePreserveTest::testMemoryFileRoundTrip() {
  APW::Memory mem;
  mem[0x00000000] = QByteArray(16, char(0x01));
  mem[0x02500010] = QByteArray::fromHex("00112233445566778899aabbccddeeff");
  QTemporaryDir tmp; QString fn = tmp.filePath("m.txt");
  QVERIFY(APW::writeMemoryFile(fn, mem));
  APW::Memory back;
  QVERIFY(APW::readMemoryFile(fn, back));
  QCOMPARE(back, mem);
}


/* Write maps (D-114): only models with a CPS write capture have one (INV-020). */
void AnytonePreserveTest::testWriteMaps_data() {
  QTest::addColumn<QString>("radio");
  QTest::addColumn<int>("blocks");
  QTest::addColumn<int>("pages");
  QTest::newRow("d868uve") << "d868uve" << 0 << 0;
  QTest::newRow("d878uv")  << "d878uv"  << 0 << 0;
  QTest::newRow("d878uv2") << "d878uv2" << 12986 << 29;   // CPS 3.06, W-01
  QTest::newRow("d578uv")  << "d578uv"  << 12841 << 30;   // CPS 1.18, W-07
  QTest::newRow("d168uv")  << "d168uv"  << 4733 << 23;    // CPS 1.07, W-09
}
void AnytonePreserveTest::testWriteMaps() {
  QFETCH(QString, radio); QFETCH(int, blocks); QFETCH(int, pages);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  const AnytoneWriteAll::Map *map = AnytoneWriteAll::forCodeplug(*cp);
  if (0 == blocks) { QVERIFY(nullptr == map); return; }
  QVERIFY(nullptr != map);
  QCOMPARE(map->pageSize, 0x4000u);
  unsigned prev = 0; int n = 0;
  for (const auto &r : map->cps) {
    QVERIFY2((0 == r.first % APW::BlockSize) && (0 == r.second % APW::BlockSize), "range not block-aligned");
    QVERIFY2(r.first < r.second, "empty range");
    QVERIFY2(r.first > prev || 0 == n, "ranges not ascending or overlapping");
    prev = r.second - 1;
    n += (r.second - r.first) / APW::BlockSize;
  }
  QCOMPARE(n, blocks);
  QCOMPARE(AnytoneWriteAll::pages(*map).size(), pages);
}

/* An unedited write everything sends only the radio's own bytes and changes nothing. */
void AnytonePreserveTest::testWriteAllNoEditSendsRadioOwn_data() {
  QTest::addColumn<QString>("radio");
  QTest::newRow("d878uv2") << QString("d878uv2");
  QTest::newRow("d578uv")  << QString("d578uv");
  QTest::newRow("d168uv")  << QString("d168uv");
}
void AnytonePreserveTest::testWriteAllNoEditSendsRadioOwn() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config config;
  QVERIFY2(load(c0, config, msg), qPrintable(msg));
  ErrorStack err;
  Config *pre = cp->preprocess(&config, err);
  QVERIFY2(pre, qPrintable(err.format()));
  const AnytoneWriteAll::Map *map = AnytoneWriteAll::forCodeplug(*cp);
  QVERIFY(nullptr != map);
  QTemporaryDir tmp;
  AnytoneWriteAll::Result res;
  Codeplug::Flags flags;
  bool ok = AnytoneWriteAll::build(*cp, *map, simulatedRadio(mem), pre, flags, res,
                                   tmp.filePath("current.yaml"), nullptr, err);
  delete pre;
  QVERIFY2(ok, qPrintable(err.format()));
  QCOMPARE(res.blocksChanged, 0u);
  QCOMPARE(res.pagesAdded, 0u);
  QVERIFY(res.send.size() > 0);
  for (auto it = res.send.cbegin(); it != res.send.cend(); it++)
    QVERIFY2(res.image.value(it.key()) == *it,
             qPrintable(QString("block 0x%1 is not the radio's own").arg(it.key(), 0, 16)));
  for (auto it = res.expected.cbegin(); it != res.expected.cend(); it++)
    QVERIFY2(res.image.value(it.key()) == *it,
             qPrintable(QString("expected block 0x%1 differs from the radio").arg(it.key(), 0, 16)));
}

/* Restore (W-09): a saved memory image is put back exactly, whatever qdmr can decode, and
 * nothing else changes. The radio is the test codeplug with some blocks altered afterwards. */
void AnytonePreserveTest::testWriteAllRestoresImageExactly_data() {
  QTest::addColumn<QString>("radio");
  QTest::newRow("d878uv2") << QString("d878uv2");
  QTest::newRow("d578uv")  << QString("d578uv");
  QTest::newRow("d168uv")  << QString("d168uv");
}
void AnytonePreserveTest::testWriteAllRestoresImageExactly() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory saved; QString msg;
  QVERIFY2(makeRadio(*cp, saved, msg), qPrintable(msg));
  // The radio now differs from the saved image: an AES-key-area block, a filler block turned
  // to 0x00 and a block outside every CPS page (as the CPS round trip did on the D168UV).
  APW::Memory now = saved;
  const unsigned key = 0x024c4040, filler = 0x02501100, outside = 0x04340000;
  saved[key] = QByteArray::fromHex("31323334353637383930414243444546");
  now[key] = QByteArray::fromHex("31323334353637383930414243443030");
  saved[filler] = QByteArray(APW::BlockSize, char(0xff));
  now[filler] = QByteArray(APW::BlockSize, char(0x00));
  saved[outside] = QByteArray::fromHex("00112233445566778899aabbccddeeff");
  now[outside] = QByteArray(APW::BlockSize, char(0xff));
  const AnytoneWriteAll::Map *map = AnytoneWriteAll::forCodeplug(*cp);
  QVERIFY(nullptr != map);
  Config config;
  ErrorStack err;
  QVERIFY2(config.readYAML(":/data/anytone_preserve_test.yaml", err), qPrintable(err.format()));
  Config *pre = cp->preprocess(&config, err);
  QVERIFY2(pre, qPrintable(err.format()));
  AnytoneWriteAll::Result res;
  Codeplug::Flags flags;
  bool ok = AnytoneWriteAll::build(*cp, *map, simulatedRadio(now), pre, flags, res, QString(),
                                   nullptr, err, &saved);
  delete pre;
  QVERIFY2(ok, qPrintable(err.format()));
  QCOMPARE(res.plan.size(), 3);
  QCOMPARE(res.blocksChanged, 3u);
  QCOMPARE(res.pagesAdded, 1u);      // the block outside every CPS page brings its page in
  for (unsigned a : {key, filler, outside}) {
    QCOMPARE(res.expected.value(a), saved[a]);   // what the radio holds after the write
    if (! AnytoneWriteAll::blank(saved[a]))       // a blank block is left to the page erase
      QCOMPARE(res.send.value(a), saved[a]);      // unless the CPS writes it (D168UV)
  }
  // Every other block of every page written ends up as the radio holds it now.
  for (auto it = res.expected.cbegin(); it != res.expected.cend(); it++) {
    if ((it.key() == key) || (it.key() == filler) || (it.key() == outside))
      continue;
    QByteArray own = now.contains(it.key()) ? now[it.key()] : QByteArray(APW::BlockSize, char(0));
    if (! AnytoneWriteAll::blank(own))
      QCOMPARE(*it, own);
  }
  // A restore onto a radio that already holds the image changes nothing.
  AnytoneWriteAll::Result again;
  Config *pre2 = cp->preprocess(&config, err);
  ok = AnytoneWriteAll::build(*cp, *map, simulatedRadio(saved), pre2, flags, again, QString(),
                              nullptr, err, &saved);
  delete pre2;
  QVERIFY2(ok, qPrintable(err.format()));
  QCOMPARE(again.plan.size(), 0);
}

/** Finds the address of the channel record named @c name in @c mem, or 0. */
static unsigned recordOf(const AnytoneCodeplug &cp, const APW::Memory &mem, const QByteArray &name) {
  for (auto it=mem.cbegin(); it!=mem.cend(); it++) {
    unsigned off = 0;
    if ((! cp.channelRecordOffset(it.key(), off)) || (0x20 != off)) continue;
    if ((it->mid(3, name.size()) == name) && (0 == it->at(3+name.size())))
      return it.key() - 0x20;
  }
  return 0;
}

/* TD-011 (W-08 finding 1, D-122): the CPS leaves a simplex channel's own frequency in its TX
 * offset field. Turning such a channel into a split one must give the right TX frequency, and
 * turning it back must give simplex again. The changed fields are written whole. */
void AnytonePreserveTest::testSimplexToSplitAndBack_data() { radios(); }
void AnytonePreserveTest::testSimplexToSplitAndBack() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));

  // The CPS's leftover: FM B (simplex, 145.6125 MHz) holds its own frequency as its offset.
  unsigned rec = recordOf(*cp, mem, "FM B");
  QVERIFY2(0 != rec, "FM B not found");
  QByteArray b0 = mem[rec];
  QCOMPARE(uint8_t(b0.at(8)) & 0xc0, 0x00);   // repeater mode: simplex
  b0.replace(4, 4, b0.mid(0, 4));
  mem[rec] = b0;
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config before;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  QCOMPARE(byName(before, "FM B")->txFrequency(), Frequency::fromMHz(145.6125)); // still simplex

  struct Case { const char *what; double rx, tx; };
  const Case cases[] = {
    {"RX only moved (W-08 case 1): split by 12.5 kHz", 145.6250, 145.6125},
    {"back to simplex", 145.6125, 145.6125},
    {"repeater split, -600 kHz", 145.6125, 145.0125},
    {"repeater split, +600 kHz", 145.6125, 146.2125},
    {"back to simplex", 145.6125, 145.6125},
  };
  for (const Case &c : cases) {
    QString cur, edited;
    QVERIFY2(readRadio(*cp, mem, cur, msg), qPrintable(msg));
    // Edit only FM B's two frequency lines (FM B is the only channel on 145.6125 MHz).
    QStringList lines = cur.split('\n');
    int at = -1;
    for (int i=0; i<lines.size(); i++) if (lines[i].trimmed() == "name: FM B") at = i;
    QVERIFY2(at >= 0, "FM B not in the read");
    for (int i=at; (i<lines.size()) && (i<at+12); i++) {
      if (lines[i].trimmed().startsWith("rxFrequency:"))
        lines[i] = lines[i].left(lines[i].indexOf("rxFrequency:")) + QString("rxFrequency: %1 MHz").arg(c.rx, 0, 'f', 4);
      if (lines[i].trimmed().startsWith("txFrequency:"))
        lines[i] = lines[i].left(lines[i].indexOf("txFrequency:")) + QString("txFrequency: %1 MHz").arg(c.tx, 0, 'f', 4);
    }
    edited = lines.join('\n');
    APW::Plan plan; QString ignored;
    QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
    QVERIFY2(changed(plan) >= 1, c.what);
    // Only FM B's first record block may change content (frequencies, offset, repeater mode).
    for (auto it=plan.cbegin(); it!=plan.cend(); it++)
      if (it->before != it->after)
        QVERIFY2(it.key() == rec, qPrintable(QString("%1: unexpected block 0x%2").arg(c.what).arg(it.key(), 0, 16)));
    APW::Memory after = apply(mem, plan);
    QString c2; Config now;
    QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
    QVERIFY2(load(c2, now, msg), qPrintable(msg));
    QVERIFY2(byName(now, "FM B")->rxFrequency() == Frequency::fromMHz(c.rx), c.what);
    QVERIFY2(byName(now, "FM B")->txFrequency() == Frequency::fromMHz(c.tx),
             qPrintable(QString("%1: TX is %2").arg(c.what, byName(now, "FM B")->txFrequency().format())));
    QCOMPARE(digitalFingerprint(now), digitalFingerprint(before));
    QCOMPARE(zoneFingerprint(now), zoneFingerprint(before));
    // Idempotent: the same edit again writes nothing.
    APW::Plan again;
    QVERIFY2(planYAML(*cp, after, edited, again, ignored, msg), qPrintable(msg));
    QCOMPARE(changed(again), 0);
    mem = after;
  }
}

/** Sets one setting of the channel named @c name in a set-up given as YAML text. */
static bool setField(QString &yaml, const QString &name, const QString &key, const QString &value) {
  QStringList lines = yaml.split('\n');
  int at = lines.indexOf(QRegularExpression("\\s+name: " + QRegularExpression::escape(name)));
  if (at < 0) return false;
  for (int i=at; (i<lines.size()) && (! lines[i].startsWith("  - ")); i++) {
    if (! lines[i].startsWith("      " + key + ":")) continue;
    lines[i] = "      " + key + ": " + value;
    while ((i+1 < lines.size()) && lines[i+1].startsWith("        "))
      lines.removeAt(i+1);   // the old value, when it took more than one line (a tone does)
    yaml = lines.join('\n');
    return true;
  }
  return false;
}

/* TD-020: settings that share a byte of a channel record (power, width and split; both tone
 * modes), changed in one edit. The field handled last used to put the radio's old value back
 * over the others, and the plan still looked right to a read-back. */
void AnytonePreserveTest::testSeveralSettingsAtOnce_data() { radios(); }
void AnytonePreserveTest::testSeveralSettingsAtOnce() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config before;
  QVERIFY2(load(c0, before, msg), qPrintable(msg));
  const unsigned rec = recordOf(*cp, mem, "FM B");
  QVERIFY2(0 != rec, "FM B not found");

  struct Case { const char *what, *width, *power, *tx, *rxTone, *txTone; };
  const Case cases[] = {
    {"width and power",         "Wide",   "Low",  "145.6125 MHz", "~", "~"},
    {"both tones",              "Wide",   "Low",  "145.6125 MHz", "{ctcss: 100.0 Hz}", "{ctcss: 123.0 Hz}"},
    {"tones become codes",      "Wide",   "Low",  "145.6125 MHz", "{dcs: n023}", "{dcs: i047}"},
    {"width, power and split",  "Narrow", "High", "145.0125 MHz", "{dcs: n023}", "{dcs: i047}"},
    {"everything, and back",    "Wide",   "Low",  "146.2125 MHz", "~", "{ctcss: 88.5 Hz}"},
    {"as it was at the start",  "Narrow", "High", "145.6125 MHz", "~", "~"},
  };
  for (const Case &c : cases) {
    QString edited, ignored;
    QVERIFY2(readRadio(*cp, mem, edited, msg), qPrintable(msg));
    QVERIFY(setField(edited, "FM B", "bandwidth", c.width));
    QVERIFY(setField(edited, "FM B", "power", c.power));
    QVERIFY(setField(edited, "FM B", "txFrequency", c.tx));
    QVERIFY(setField(edited, "FM B", "rxTone", c.rxTone));
    QVERIFY(setField(edited, "FM B", "txTone", c.txTone));
    Config want;
    QVERIFY2(load(edited, want, msg), qPrintable(msg));
    APW::Plan plan;
    QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
    QVERIFY2(changed(plan) >= 1, c.what);
    for (auto it=plan.cbegin(); it!=plan.cend(); it++)
      if (it->before != it->after)
        QVERIFY2((it.key() >= rec) && (it.key() < rec+0x40),
                 qPrintable(QString("%1: unexpected block 0x%2").arg(c.what).arg(it.key(), 0, 16)));
    mem = apply(mem, plan);

    QString c2; Config now;
    QVERIFY2(readRadio(*cp, mem, c2, msg), qPrintable(msg));
    QVERIFY2(load(c2, now, msg), qPrintable(msg));
    QVERIFY(byName(want, "FM B") && byName(now, "FM B"));
    FMChannel *w = byName(want, "FM B")->as<FMChannel>(), *n = byName(now, "FM B")->as<FMChannel>();
    QVERIFY2(n->bandwidth() == w->bandwidth(), qPrintable(QString("%1: width").arg(c.what)));
    QVERIFY2(n->power() == w->power(), qPrintable(QString("%1: power").arg(c.what)));
    QVERIFY2(n->rxFrequency() == w->rxFrequency(), qPrintable(QString("%1: RX").arg(c.what)));
    QVERIFY2(n->txFrequency() == w->txFrequency(), qPrintable(QString("%1: TX").arg(c.what)));
    QVERIFY2(n->rxTone() == w->rxTone(), qPrintable(QString("%1: RX tone").arg(c.what)));
    QVERIFY2(n->txTone() == w->txTone(), qPrintable(QString("%1: TX tone").arg(c.what)));
    QCOMPARE(digitalFingerprint(now), digitalFingerprint(before));
    QCOMPARE(zoneFingerprint(now), zoneFingerprint(before));
    // Idempotent: the same edit again writes nothing.
    APW::Plan again;
    QVERIFY2(planYAML(*cp, mem, edited, again, ignored, msg), qPrintable(msg));
    QCOMPARE(again.size(), 0);
  }
}

/** The radio's scan lists as "place name: members", read straight from its memory, so that a
 * fault shared by qdmr's encoding and decoding can't hide. */
static QStringList scanListRecords(const APW::Memory &mem) {
  const unsigned bitmap = 0x024c1340, records = 0x01080000, step = 0x200;
  QStringList out;
  for (unsigned i=0; i<16; i++) {
    if (! (uint8_t(mem.value(bitmap).at(i/8)) & (1 << (i%8)))) continue;
    QByteArray rec;
    for (unsigned off=0; off<0x90; off+=APW::BlockSize)
      rec += mem.value(records + i*step + off, QByteArray(APW::BlockSize, 0));
    QByteArray name = rec.mid(0x0f, 16);
    if (name.contains('\0')) name.truncate(name.indexOf('\0'));
    QStringList members;
    for (unsigned n=0; n<50; n++) {
      unsigned m = uint8_t(rec.at(0x20+2*n)) | (unsigned(uint8_t(rec.at(0x21+2*n))) << 8);
      if (0xffff != m) members << QString::number(m);
    }
    out << QString("%1 %2: %3").arg(i).arg(QString::fromLatin1(name), members.join(","));
  }
  return out;
}

/* TD-019: scan lists keep their places, as zones do. In a radio with a gap in its scan lists, a
 * change to a list after the gap used to be written into the gap's place. */
void AnytonePreserveTest::testScanListsKeepTheirPlaces_data() { radios(); }
void AnytonePreserveTest::testScanListsKeepTheirPlaces() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0, c1, c2, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config start;
  QVERIFY2(load(c0, start, msg), qPrintable(msg));
  QMap<QString, QString> id;   // channel ids in what a read gives
  QMap<QString, int> slot;
  for (int i=0; i<start.channelList()->count(); i++) {
    Channel *ch = start.channelList()->channel(i);
    slot[ch->name()] = AnytoneCodeplug::channelSlot(ch);
    QRegularExpressionMatch m = QRegularExpression("id: (\\S+)\n\\s+name: " + QRegularExpression::escape(ch->name()) + "\n").match(c0);
    QVERIFY(m.hasMatch());
    id[ch->name()] = m.captured(1);
  }
  const QString a = id["FM A"], b = id["FM B"];
  const int sa = slot["FM A"], sb = slot["FM B"];

  // 1. Three lists; channel FM B names the third one.
  QString three = c0;
  int at = three.indexOf(QRegularExpression("\n[a-zA-Z]"), three.indexOf("\nscanLists:")+1);
  QVERIFY(at > 0);
  three.insert(at, QString("\n  - id: s2\n    name: SECOND\n    channels: [%1]"
                           "\n  - id: s3\n    name: THIRD\n    channels: [%1, %2]").arg(a, b));
  QRegularExpression fmB("(\n      name: FM B\n)");
  QVERIFY(! three.contains(QRegularExpression("\n      scanListRef: "))); // no channel names a list yet
  three.replace(fmB, "\\1      scanListRef: s3\n");
  QVERIFY2(planYAML(*cp, mem, three, plan, ignored, msg), qPrintable(msg));
  mem = apply(mem, plan);
  const QString kw = scanListRecords(mem).value(0);
  QVERIFY(kw.startsWith("0 KW: "));
  const QString third = QString("2 THIRD: %1,%2").arg(sa).arg(sb);
  QCOMPARE(scanListRecords(mem), QStringList({kw, QString("1 SECOND: %1").arg(sa), third}));

  // 2. Remove the second: the third stays where it is, and FM B still names it.
  QVERIFY2(readRadio(*cp, mem, c1, msg), qPrintable(msg));
  QRegularExpression second("\n  - id: [^\n]+\n    name: SECOND\n(    [^\n]*\n)*?(?=  - id: |[a-zA-Z])");
  QCOMPARE(c1.count(second), 1);
  QString gap = c1;
  gap.replace(second, "\n");
  QVERIFY2(planYAML(*cp, mem, gap, plan, ignored, msg), qPrintable(msg));
  mem = apply(mem, plan);
  QCOMPARE(scanListRecords(mem), QStringList({kw, third}));
  QVERIFY2(readRadio(*cp, mem, c1, msg), qPrintable(msg));
  Config mid;
  QVERIFY2(load(c1, mid, msg), qPrintable(msg));
  QVERIFY(byName(mid, "FM B")->as<FMChannel>()->scanList());
  QCOMPARE(byName(mid, "FM B")->as<FMChannel>()->scanList()->name(), QString("THIRD"));
  QCOMPARE(AnytoneCodeplug::scanListSlot(byName(mid, "FM B")->as<FMChannel>()->scanList()), 2);

  // 3. An unedited write onto a radio with a gap changes nothing.
  QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  // 4. Change the list after the gap: only its own record changes.
  QString edited = c1;
  QRegularExpression thirdMembers("(\n    name: THIRD\n    channels: )\\[[^\\]]*\\]");
  QCOMPARE(edited.count(thirdMembers), 1);
  edited.replace(thirdMembers, QString("\\1[%1]").arg(b));
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  QVERIFY(changed(plan) >= 1);
  for (auto it=plan.cbegin(); it!=plan.cend(); it++)
    if (it->before != it->after)
      QVERIFY2((it.key() >= 0x01080400) && (it.key() < 0x01080490),
               qPrintable(QString("unexpected block 0x%1").arg(it.key(), 0, 16)));
  mem = apply(mem, plan);
  const QString third2 = QString("2 THIRD: %1").arg(sb);
  QCOMPARE(scanListRecords(mem), QStringList({kw, third2}));

  // 5. A new list fills the gap; the others stay.
  QVERIFY2(readRadio(*cp, mem, c1, msg), qPrintable(msg));
  QString added = c1;
  at = added.indexOf(QRegularExpression("\n[a-zA-Z]"), added.indexOf("\nscanLists:")+1);
  added.insert(at, QString("\n  - id: s4\n    name: FOURTH\n    channels: [%1]").arg(a));
  QVERIFY2(planYAML(*cp, mem, added, plan, ignored, msg), qPrintable(msg));
  mem = apply(mem, plan);
  QCOMPARE(scanListRecords(mem), QStringList({kw, QString("1 FOURTH: %1").arg(sa), third2}));

  QVERIFY2(readRadio(*cp, mem, c2, msg), qPrintable(msg));
  Config now;
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  QCOMPARE(digitalFingerprint(now), digitalFingerprint(start));
  QCOMPARE(zoneFingerprint(now), zoneFingerprint(start));
}

/** The same set-up as an older version saved it: without the places in one of its sections. */
static QString withoutPlaces(QString yaml, const QString &section) {
  int from = yaml.indexOf("\n" + section + ":");
  int to = yaml.indexOf(QRegularExpression("\n[a-zA-Z]"), from+1);
  if (to < 0) to = yaml.size();
  QString part = yaml.mid(from, to-from);
  part.remove(QRegularExpression("\n +anytone:(?=\n +memorySlot: [0-9]+(\n    name:|\n  - |$))"));
  part.remove(QRegularExpression("\n +memorySlot: [0-9]+"));
  part.remove(QRegularExpression(", memorySlot: [0-9]+(?=\\})"));  // talkgroups are written on one line
  return yaml.left(from) + part + yaml.mid(to);
}

/** Adds a scan list to a set-up given as YAML text. */
static QString withList(QString yaml, const QString &name, const QString &chId, const QString &more="") {
  int at = yaml.indexOf(QRegularExpression("\n[a-zA-Z]"), yaml.indexOf("\nscanLists:")+1);
  return yaml.insert(at, QString("\n  - id: snew\n    name: %1\n    channels: [%2]%3").arg(name, chId, more));
}

/** Gives the named element another place. */
static bool setPlace(QString &yaml, const QString &section, const QString &name, int place) {
  int from = yaml.indexOf("\n" + section + ":");
  int at = yaml.indexOf(QRegularExpression("\n +name: " + QRegularExpression::escape(name) + "\n"), from);
  QRegularExpression re("\n( +)memorySlot: [0-9]+");
  QRegularExpressionMatch m = re.match(yaml, at);
  if ((from < 0) || (at < 0) || (! m.hasMatch())) return false;
  yaml.replace(m.capturedStart(0), m.capturedLength(0), QString("\n%1memorySlot: %2").arg(m.captured(1)).arg(place));
  return true;
}

/* TD-010: set-ups saved before channels, zones and scan lists had places don't say where these
 * belong. In a radio with gaps they were written into the gaps, and the write reported success. */
void AnytonePreserveTest::testOldFilesCannotMoveAnything_data() { radios(); }
void AnytonePreserveTest::testOldFilesCannotMoveAnything() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, c1, c2, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));

  // 1. No gaps: nothing in an old file would move, so it is as good as a new one.
  QString old = withoutPlaces(withoutPlaces(withoutPlaces(c0, "channels"), "zones"), "scanLists");
  old = withoutPlaces(old, "contacts");
  QVERIFY(! old.contains("memorySlot"));
  QVERIFY2(planYAML(*cp, mem, old, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);
  // The only scan list, under another name, stays where it is.
  QString renamed = old;
  QCOMPARE(renamed.count("\n    name: KW\n"), 1);
  renamed.replace("\n    name: KW\n", "\n    name: OTHER\n");
  QVERIFY2(planYAML(*cp, mem, renamed, plan, ignored, msg), qPrintable(msg));
  QVERIFY(scanListRecords(apply(mem, plan)).value(0).startsWith("0 OTHER: "));

  // 2. A radio with gaps in all three. The edit gives the places, so it may move things.
  QString gaps = c0;
  QVERIFY(setPlace(gaps, "channels", "FM B", 40));
  QVERIFY(setPlace(gaps, "zones", "Zu Hause2", 6));
  QVERIFY(setPlace(gaps, "scanLists", "KW", 3));
  QVERIFY2(planYAML(*cp, mem, gaps, plan, ignored, msg), qPrintable(msg));
  mem = apply(mem, plan);
  QVERIFY2(readRadio(*cp, mem, c1, msg), qPrintable(msg));
  Config held;
  QVERIFY2(load(c1, held, msg), qPrintable(msg));
  QCOMPARE(zonePlaces(held), QStringList({"Zu Hause@0", "Zu Hause2@6"}));
  QCOMPARE(AnytoneCodeplug::channelSlot(byName(held, "FM B")), 40);
  const QString kw = scanListRecords(mem).value(0);
  QVERIFY(kw.startsWith("3 KW: "));
  QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  // 3. Old files are refused, and the message names what would have moved.
  auto refused = [&](const QString &yaml, const QString &name) -> bool {
    msg.clear();
    bool ok = planYAML(*cp, mem, yaml, plan, ignored, msg);
    return (! ok) && plan.isEmpty() && msg.contains("memorySlot") && msg.contains("'" + name + "'");
  };
  const QString oldZones = withoutPlaces(c1, "zones"), oldLists = withoutPlaces(c1, "scanLists");
  QVERIFY2(refused(withoutPlaces(c1, "channels"), "FM B"), qPrintable(msg));
  QVERIFY2(refused(oldZones, "Zu Hause2 A"), qPrintable(msg));
  QVERIFY2(refused(oldLists, "KW"), qPrintable(msg));
  //    ... also with a new zone or list in them,
  QString edited = oldZones;
  QVERIFY(addChannelAndZone(edited, "chnew", "NEW CH", "NEW ZONE"));
  QVERIFY2(refused(edited, "Zu Hause2 A"), qPrintable(msg));
  const QString fmA = QRegularExpression("id: (\\S+)\n +name: FM A\n").match(c1).captured(1);
  QVERIFY(! fmA.isEmpty());
  QVERIFY2(refused(withList(oldLists, "NEW LIST", fmA), "KW"), qPrintable(msg));
  //    ... or with the one that would move renamed.
  edited = oldZones;
  edited.replace("\n    name: Zu Hause2\n", "\n    name: Away\n");
  QVERIFY2(refused(edited, "Away A"), qPrintable(msg));
  edited = oldLists;
  edited.replace("\n    name: KW\n", "\n    name: OTHER\n");
  QVERIFY2(refused(edited, "OTHER"), qPrintable(msg));
  //    One zone without its place among others that have theirs is no new zone either.
  edited = c1;
  QVERIFY(setPlace(edited, "zones", "Zu Hause2", 999));
  edited.remove(QRegularExpression("\n +memorySlot: 999"));
  QVERIFY2(refused(edited, "Zu Hause2 A"), qPrintable(msg));

  // 4. New ones need no place: they fill the gaps, and nothing else moves.
  edited = withList(c1, "NEW LIST", fmA);
  QVERIFY(addChannelAndZone(edited, "chnew", "NEW CH", "NEW ZONE"));
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  Config now;
  QVERIFY2(load(c2, now, msg), qPrintable(msg));
  QCOMPARE(zonePlaces(now), QStringList({"Zu Hause@0", "NEW ZONE@2", "Zu Hause2@6"}));
  QCOMPARE(AnytoneCodeplug::channelSlot(byName(now, "FM B")), 40);
  QCOMPARE(scanListRecords(after).size(), 2);
  QVERIFY(scanListRecords(after).value(0).startsWith("0 NEW LIST: "));
  QCOMPARE(scanListRecords(after).value(1), kw);

  // 5. A new list in place of the only one looks like an old file, unless it says where it goes.
  edited = c1;
  edited.remove(QRegularExpression("\n  - id: [^\n]+\n    name: KW\n(    [^\n]*\n)*?(?=[a-zA-Z])"));
  QVERIFY(! edited.contains("name: KW\n"));
  edited.replace("\nscanLists:", "\nscanLists:\n");
  QVERIFY2(refused(withList(edited, "NEW LIST", fmA), "NEW LIST"), qPrintable(msg));
  edited = withList(edited, "NEW LIST", fmA, "\n    anytone:\n      memorySlot: 0");
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(scanListRecords(after).size(), 1);
  QVERIFY(scanListRecords(after).value(0).startsWith("0 NEW LIST: "));
}

/* Talkgroups (digital contacts). Everything below reads and changes the radio's memory directly,
 * so that a fault shared by qdmr's encoding and decoding can't hide. The radio keeps
 *  - a bitmap of the places in use (a cleared bit = in use),
 *  - one record of 100 bytes per place, four to an allocated block of memory, and
 *  - two lists it looks talkgroups up in: the places in the order shown, and number -> place,
 *    sorted. Both end with 0xffffffff. */
namespace {
const unsigned tgBitmap = 0x02640000, tgRecords = 0x02680000, tgOrder = 0x02600000, tgMost = 10000;

unsigned tgNumbers(const QString &radio) {
  return (("d878uv2" == radio) || ("d578uv" == radio)) ? 0x04800000 : 0x04340000;
}

unsigned tgRecord(int place) { return tgRecords + (place/1000)*0x40000 + (place%1000)*100; }

QByteArray bytesAt(const APW::Memory &mem, unsigned addr, unsigned size) {
  QByteArray out;
  for (unsigned a=addr-addr%16; a<addr+size; a+=16)
    out += mem.value(a, QByteArray(16, 0));
  return out.mid(addr%16, size);
}

void setBytes(APW::Memory &mem, unsigned addr, const QByteArray &data) {
  for (int i=0; i<data.size(); i++) {
    unsigned a = addr+i, block = a-a%16;
    if (! mem.contains(block)) mem[block] = QByteArray(16, 0);
    mem[block][int(a%16)] = data.at(i);
  }
}

quint32 u32(const QByteArray &b, int at=0) {
  return uint8_t(b.at(at)) | (quint32(uint8_t(b.at(at+1)))<<8)
      | (quint32(uint8_t(b.at(at+2)))<<16) | (quint32(uint8_t(b.at(at+3)))<<24);
}

QByteArray le32(quint32 v) {
  QByteArray b(4, 0);
  for (int i=0; i<4; i++) b[i] = char((v >> (8*i)) & 0xff);
  return b;
}

/** Each talkgroup's 100 bytes, by place. */
QMap<int, QByteArray> tgHeld(const APW::Memory &mem) {
  QMap<int, QByteArray> out;
  QByteArray bits = bytesAt(mem, tgBitmap, tgMost/8);
  for (unsigned i=0; i<tgMost; i++)
    if (! (uint8_t(bits.at(i/8)) & (1<<(i%8))))
      out[i] = bytesAt(mem, tgRecord(i), 100);
  return out;
}

/** "name number type" of a record. */
QString tgText(const QByteArray &record) {
  QByteArray name = record.mid(1, 16);
  if (name.contains('\0')) name.truncate(name.indexOf('\0'));
  return QString("%1 %2 %3").arg(QString::fromLatin1(name), QString::fromLatin1(record.mid(0x23, 4).toHex()))
      .arg(int(uint8_t(record.at(0))));
}

quint32 tgKey(const QByteArray &record) {
  return (record.mid(0x23, 4).toHex().toUInt(nullptr, 16) << 1) | ((1 == record.at(0)) ? 1 : 0);
}

QList<int> tgOrderList(const APW::Memory &mem) {
  QList<int> out;
  for (unsigned i=0; i<tgMost; i++) {
    unsigned addr = tgOrder+4*i;
    if (! mem.contains(addr-addr%16)) break;
    quint32 place = u32(bytesAt(mem, addr, 4));
    if (0xffffffff == place) break;
    out << int(place);
  }
  return out;
}

/** What is wrong with the two lists; empty if both name every talkgroup exactly once. */
QString tgListFault(const APW::Memory &mem, const QString &radio) {
  QMap<int, QByteArray> held = tgHeld(mem);
  QList<int> order = tgOrderList(mem);
  std::sort(order.begin(), order.end());
  if (order != held.keys())
    return QString("order list names %1 places, the radio holds %2").arg(order.size()).arg(held.size());
  QList<QPair<quint32, quint32>> want, have;
  for (auto it=held.cbegin(); it!=held.cend(); it++) want << qMakePair(tgKey(*it), quint32(it.key()));
  std::sort(want.begin(), want.end());
  for (unsigned i=0; i<=tgMost; i++) {
    QByteArray e = bytesAt(mem, tgNumbers(radio)+8*i, 8);
    if (0xffffffff == u32(e)) break;
    have << qMakePair(u32(e), u32(e, 4));
  }
  if (have != want)
    return QString("number list has %1 entries, not the right %2").arg(have.size()).arg(want.size());
  return QString();
}

/** Makes the radio hold exactly the talkgroups at these places, shown in this order. */
void tgSet(APW::Memory &mem, const QString &radio, const QList<int> &order) {
  const int was = int(std::max(tgHeld(mem).size(), order.size()));
  QByteArray bits(tgMost/8, char(0xff));
  QByteArray places;
  QList<QPair<quint32, quint32>> numbers;
  for (int p : order) {
    bits[p/8] = char(uint8_t(bits.at(p/8)) & ~(1<<(p%8)));
    places += le32(quint32(p));
    numbers << qMakePair(tgKey(bytesAt(mem, tgRecord(p), 100)), quint32(p));
  }
  std::sort(numbers.begin(), numbers.end());
  QByteArray table;
  for (auto n : numbers) table += le32(n.first) + le32(n.second);
  setBytes(mem, tgBitmap, bits);
  setBytes(mem, tgOrder, places + QByteArray(4*(was-order.size()) + ((was%4) ? 4*(4-was%4) : 0), char(0xff)));
  setBytes(mem, tgNumbers(radio), table + QByteArray(8*(was-order.size()) + ((was%2) ? 8 : 16), char(0xff)));
}

/** The set-up's own id of a talkgroup. */
QString tgId(const QString &yaml, const QString &name) {
  return QRegularExpression("dmr: \\{id: ([^,]+), name: \"?" + QRegularExpression::escape(name) + "\"?,").match(yaml).captured(1);
}

QString withTalkgroup(QString yaml, const QString &id, const QString &name, unsigned number, int place=-1) {
  int at = yaml.indexOf(QRegularExpression("\n[a-zA-Z]"), yaml.indexOf("\ncontacts:")+1);
  return yaml.insert(at, QString("\n  - dmr: {id: %1, name: %2, ring: false, type: GroupCall, number: %3%4}")
                     .arg(id, name).arg(number)
                     .arg((place < 0) ? QString() : QString(", anytone: {memorySlot: %1}").arg(place)));
}

QString withoutTalkgroup(QString yaml, const QString &name) {
  return yaml.remove(QRegularExpression("\n  - dmr: \\{id: [^,]+, name: \"?" + QRegularExpression::escape(name) + "\"?,[^\n]*"));
}

QString withDigitalChannel(QString yaml, const QString &id, const QString &name, const QString &contact) {
  return yaml.insert(yaml.indexOf("\nzones:")+1, QString(
      "  - dmr:\n      id: %1\n      name: %2\n      rxFrequency: 439.5 MHz\n      txFrequency: 439.5 MHz\n"
      "      colorCode: 1\n      timeSlot: TS1\n      contact: %3\n").arg(id, name, contact));
}

/** The place of the talkgroup a channel names, from the channel's record. */
int tgOfChannel(const AnytoneCodeplug &cp, const APW::Memory &mem, const QByteArray &channel) {
  unsigned rec = recordOf(cp, mem, channel);
  return rec ? int(u32(bytesAt(mem, rec+0x14, 4))) : -2;
}

/** The test radio, but no group list names the talkgroup "Regional" (place 1). */
bool makeRadioWithSpare(AnytoneCodeplug &cp, APW::Memory &mem, QString &msg) {
  QString c0, ignored; APW::Plan plan;
  if (! (makeRadio(cp, mem, msg) && readRadio(cp, mem, c0, msg))) return false;
  QString id = tgId(c0, "Regional");
  int at = c0.indexOf("\ngroupLists:"), end = c0.indexOf("\nchannels:");
  QString lists = c0.mid(at, end-at);
  if (id.isEmpty() || (1 != lists.count(", " + id + ","))) { msg = "unexpected group lists: " + lists; return false; }
  lists.replace(", " + id + ",", ",");
  c0.replace(at, end-at, lists);
  if (! planYAML(cp, mem, c0, plan, ignored, msg)) return false;
  mem = apply(mem, plan);
  return true;
}
}

/* A talkgroup keeps its place. In a radio with a gap in its talkgroups a new one used to be
 * written over the last one, and the write reported success. */
void AnytonePreserveTest::testTalkgroupsKeepTheirPlaces_data() { radios(); }
void AnytonePreserveTest::testTalkgroupsKeepTheirPlaces() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, c1, c2, ignored, edited;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  QCOMPARE(tgHeld(mem).size(), 6);
  QCOMPARE(tgListFault(mem, radio), QString());

  // 1. No gap: two new ones go to the end.
  edited = withTalkgroup(withTalkgroup(c0, "n7", "SEVEN", 7001), "n8", "EIGHT", 7002);
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  mem = apply(mem, plan);
  QCOMPARE(tgHeld(mem).size(), 8);
  QCOMPARE(tgText(tgHeld(mem)[6]), QString("SEVEN 00007001 1"));
  QCOMPARE(tgText(tgHeld(mem)[7]), QString("EIGHT 00007002 1"));
  QCOMPARE(tgListFault(mem, radio), QString());

  // 2. A gap where SEVEN was, and an order of the radio's own. Reading it changes nothing.
  const QList<int> order = {3, 0, 1, 2, 7, 4, 5};
  tgSet(mem, radio, order);
  const QMap<int, QByteArray> held = tgHeld(mem);
  QCOMPARE(held.keys(), QList<int>({0, 1, 2, 3, 4, 5, 7}));
  QCOMPARE(tgListFault(mem, radio), QString());
  QVERIFY2(readRadio(*cp, mem, c1, msg), qPrintable(msg));
  QVERIFY(tgId(c1, "SEVEN").isEmpty() && (! tgId(c1, "EIGHT").isEmpty()));
  QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  // 3. A new one, used by a new channel, goes into the gap. Every other one stays, byte for byte.
  edited = withDigitalChannel(withTalkgroup(c1, "ntg", "NEW TG", 16770001), "nch", "TG CH", "ntg");
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QMap<int, QByteArray> now = tgHeld(after);
  for (auto it=held.cbegin(); it!=held.cend(); it++)
    QVERIFY2(now.value(it.key()) == *it, qPrintable(QString("talkgroup %1 changed").arg(it.key())));
  QCOMPARE(now.size(), 8);
  QCOMPARE(tgText(now.value(6)), QString("NEW TG 16770001 1"));
  QCOMPARE(tgListFault(after, radio), QString());
  QCOMPARE(tgOrderList(after), order + QList<int>({6}));
  QCOMPARE(tgOfChannel(*cp, after, "TG CH"), 6);
  QCOMPARE(tgOfChannel(*cp, after, "HRV DB0LDS"), 5);
  QVERIFY2(readRadio(*cp, after, c2, msg), qPrintable(msg));
  QVERIFY2(planYAML(*cp, after, c2, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  // 4. Two new ones: the gap, then the end.
  edited = withTalkgroup(withTalkgroup(c1, "na", "NEW A", 16770001), "nb", "NEW B", 16770002);
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(tgText(tgHeld(after).value(6)), QString("NEW A 16770001 1"));
  QCOMPARE(tgText(tgHeld(after).value(8)), QString("NEW B 16770002 1"));
  QCOMPARE(tgListFault(after, radio), QString());

  // 5. Renaming the one after the gap changes its own record and nothing else.
  edited = c1;
  QCOMPARE(edited.count("name: EIGHT,"), 1);
  edited.replace("name: EIGHT,", "name: RENAMED,");
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  QVERIFY(changed(plan) >= 1);
  for (auto it=plan.cbegin(); it!=plan.cend(); it++)
    if (it->before != it->after)
      QVERIFY2((it.key()+16 > tgRecord(7)) && (it.key() < tgRecord(8)),
               qPrintable(QString("unexpected block 0x%1").arg(it.key(), 0, 16)));
  QCOMPARE(tgText(tgHeld(apply(mem, plan)).value(7)), QString("RENAMED 00007002 1"));

  // 6. Removing one moves no other, and both lists end where they should.
  QVERIFY2(planYAML(*cp, mem, withoutTalkgroup(c1, "EIGHT"), plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  now = tgHeld(after);
  QCOMPARE(now.keys(), QList<int>({0, 1, 2, 3, 4, 5}));
  for (auto it=now.cbegin(); it!=now.cend(); it++)
    QVERIFY(*it == held.value(it.key()));
  QCOMPARE(tgOrderList(after), QList<int>({3, 0, 1, 2, 4, 5}));
  QCOMPARE(tgListFault(after, radio), QString());

  // 7. An older file doesn't say where the talkgroups belong (TD-010): refused, as EIGHT would move.
  msg.clear();
  QVERIFY(! planYAML(*cp, mem, withoutPlaces(c1, "contacts"), plan, ignored, msg));
  QVERIFY2(msg.contains("memorySlot") && msg.contains("'EIGHT'"), qPrintable(msg));
  QCOMPARE(plan.size(), 0);
}

/* A new talkgroup beside others in the same block of memory, over whatever is left there. It used
 * to be merged bit by bit onto memory the radio had never written (0xff): its number came out as
 * ffffffff. The two lists have leftovers after their end, too. */
void AnytonePreserveTest::testNewTalkgroupOverLeftovers_data() { radios(); }
void AnytonePreserveTest::testNewTalkgroupOverLeftovers() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  for (int fill : {0x00, 0xff, 0x5a}) {
    APW::Memory mem, after; QString msg, c0, c1, ignored;
    APW::Plan plan;
    QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
    // Six talkgroups. Places 6 and 7 share a block with 4 and 5; both lists end after entry 6.
    setBytes(mem, tgRecord(6), QByteArray(200, char(fill)));
    setBytes(mem, tgOrder+4*7, QByteArray(4, char(fill)));
    setBytes(mem, tgNumbers(radio)+8*7, QByteArray(8, char(fill)));
    setBytes(mem, tgRecord(0)+7, QByteArray(10, char(fill)));   // after "Local" and its end
    const QMap<int, QByteArray> held = tgHeld(mem);
    QCOMPARE(tgListFault(mem, radio), QString());
    QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
    QVERIFY2(planYAML(*cp, mem, c0, plan, ignored, msg), qPrintable(msg));
    QCOMPARE(plan.size(), 0);

    c1 = withTalkgroup(c0, "na", "NEW A", 16770001);
    for (int n : {1, 2, 3}) {
      if (2 == n) c1 = withTalkgroup(c1, "nb", "NEW B", 23);
      if (3 == n) c1 = withTalkgroup(c1, "nc", "NEW C", 1);
      QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
      after = apply(mem, plan);
      QMap<int, QByteArray> now = tgHeld(after);
      QCOMPARE(now.size(), 6+n);
      for (int p=0; p<6; p++)
        QVERIFY2(now.value(p) == held.value(p), qPrintable(QString("talkgroup %1 changed").arg(p)));
      QCOMPARE(tgText(now.value(6)), QString("NEW A 16770001 1"));
      if (n > 1) QCOMPARE(tgText(now.value(7)), QString("NEW B 00000023 1"));
      if (n > 2) QCOMPARE(tgText(now.value(8)), QString("NEW C 00000001 1"));
      QCOMPARE(tgListFault(after, radio), QString());
    }

    // A longer name goes over what was left after the shorter one.
    c1 = c0;
    c1.replace(QRegularExpression("(dmr: \\{id: [^,]+, name: )Local,"), "\\1Local Longer,");
    QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
    QCOMPARE(tgText(tgHeld(apply(mem, plan)).value(0)), QString("Local Longer 00000009 1"));
  }
}

/* A channel that names a talkgroup the radio marks unused. qdmr read it as a channel without one,
 * and said nothing; the next new talkgroup in that place would have become the channel's. */
void AnytonePreserveTest::testChannelWithoutItsTalkgroupIsRefused_data() { radios(); }
void AnytonePreserveTest::testChannelWithoutItsTalkgroupIsRefused() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem; QString msg, c0, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  tgSet(mem, radio, {0, 1, 2, 3, 4});
  QVERIFY(! planYAML(*cp, mem, c0, plan, ignored, msg));
  QVERIFY2(msg.contains("talkgroup") && msg.contains("'HRV DB0LDS'"), qPrintable(msg));
  QVERIFY(! msg.contains("'DL DB0LDS'"));
  QCOMPARE(plan.size(), 0);
}

/* Places far apart, in other banks of memory, and past the end. */
void AnytonePreserveTest::testTalkgroupsInFarPlaces_data() { radios(); }
void AnytonePreserveTest::testTalkgroupsInFarPlaces() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, c1, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  c1 = withTalkgroup(withTalkgroup(c0, "na", "NEW A", 16770001, 9999), "nb", "NEW B", 16770002, 1002);
  QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(tgHeld(after).keys(), QList<int>({0, 1, 2, 3, 4, 5, 1002, 9999}));
  QCOMPARE(tgText(tgHeld(after).value(1002)), QString("NEW B 16770002 1"));
  QCOMPARE(tgText(tgHeld(after).value(9999)), QString("NEW A 16770001 1"));
  QCOMPARE(tgListFault(after, radio), QString());
  QVERIFY2(readRadio(*cp, after, c1, msg), qPrintable(msg));
  QVERIFY2(planYAML(*cp, after, c1, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  msg.clear();
  QVERIFY(! planYAML(*cp, mem, withTalkgroup(c0, "na", "TOO FAR", 16770001, 10000), plan, ignored, msg));
  QVERIFY2(msg.contains("'TOO FAR'") && msg.contains("10000"), qPrintable(msg));
}

/* A gap before the talkgroup that DMR APRS sends to. Looking for that one ended qdmr with an
 * access violation. */
void AnytonePreserveTest::testGapBeforeTheAPRSTalkgroup_data() { radios(); }
void AnytonePreserveTest::testGapBeforeTheAPRSTalkgroup() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadioWithSpare(*cp, mem, msg), qPrintable(msg));
  tgSet(mem, radio, {0, 2, 3, 4, 5});
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  Config held;
  QVERIFY2(load(c0, held, msg), qPrintable(msg));
  QCOMPARE(held.contacts()->count(), 5);
  QStringList aprs;
  for (int i=0; i<held.posSystems()->count(); i++)
    if (held.posSystems()->system(i)->is<DMRAPRSSystem>())
      aprs << held.posSystems()->system(i)->as<DMRAPRSSystem>()->contact()->name();
  QCOMPARE(aprs, QStringList({"BM APRS"}));
  QVERIFY2(planYAML(*cp, mem, c0, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  QVERIFY2(planYAML(*cp, mem, withTalkgroup(c0, "na", "NEW A", 16770001), plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(tgHeld(after).keys(), QList<int>({0, 1, 2, 3, 4, 5}));
  QCOMPARE(tgText(tgHeld(after).value(1)), QString("NEW A 16770001 1"));
  QCOMPARE(tgListFault(after, radio), QString());
}

/* DMR APRS may send to a number that isn't among the radio's talkgroups. qdmr then makes one up to
 * show it. That one isn't in the radio, so it must not take a place from a new one. */
void AnytonePreserveTest::testAPRSOnlyTalkgroupTakesNoPlace_data() { radios(); }
void AnytonePreserveTest::testAPRSOnlyTalkgroupTakesNoPlace() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, c1, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  tgSet(mem, radio, {0, 1, 2, 3, 5});   // BM APRS was at 4
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  QVERIFY2(planYAML(*cp, mem, c0, plan, ignored, msg), qPrintable(msg));
  QCOMPARE(plan.size(), 0);

  c1 = withTalkgroup(withTalkgroup(c0, "na", "NEW A", 16770001), "nb", "NEW B", 16770002);
  QVERIFY2(planYAML(*cp, mem, c1, plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(tgHeld(after).keys(), QList<int>({0, 1, 2, 3, 4, 5, 6}));
  QCOMPARE(tgText(tgHeld(after).value(4)), QString("NEW A 16770001 1"));
  QCOMPARE(tgText(tgHeld(after).value(6)), QString("NEW B 16770002 1"));
  QCOMPARE(tgListFault(after, radio), QString());

  // A channel that uses the made-up one makes it a real one.
  QString made = QRegularExpression("dmr: \\{id: ([^,]+), [^\n]*number: 262999[,}]").match(c0).captured(1);
  QVERIFY(! made.isEmpty());
  QVERIFY2(planYAML(*cp, mem, withDigitalChannel(c0, "nch", "TG CH", made), plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QCOMPARE(tgHeld(after).keys(), QList<int>({0, 1, 2, 3, 4, 5}));
  QCOMPARE(tgHeld(after).value(4).mid(0x23, 4).toHex(), QByteArray("00262999"));
  QCOMPARE(tgOfChannel(*cp, after, "TG CH"), 4);
  QCOMPARE(tgListFault(after, radio), QString());
}

/* All 10,000 places in use: one more is refused; one taken out makes room for one. */
void AnytonePreserveTest::testFullTalkgroupList_data() {
  QTest::addColumn<QString>("radio");
  for (const char *r : {"d878uv", "d878uv2", "d578uv"})   // the three ways talkgroups were laid out
    QTest::newRow(r) << QString(r);
}
void AnytonePreserveTest::testFullTalkgroupList() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, c1, ignored;
  APW::Plan plan;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  QList<int> all;
  for (int p=0; p<int(tgMost); p++) {
    all << p;
    if (p < 6) continue;
    QByteArray rec(100, 0);
    rec[0] = 1;
    QByteArray name = "MADE UP " + QByteArray::number(p);
    rec.replace(1, name.size(), name);
    rec.replace(0x23, 4, QByteArray::fromHex(QByteArray::number(5000000+p).rightJustified(8, '0')));
    setBytes(mem, tgRecord(p), rec);
  }
  tgSet(mem, radio, all);
  const QMap<int, QByteArray> held = tgHeld(mem);
  QCOMPARE(held.size(), int(tgMost));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));

  c1 = withTalkgroup(c0, "na", "ONE MORE", 16770001);
  msg.clear();
  QVERIFY(! planYAML(*cp, mem, c1, plan, ignored, msg));
  QVERIFY2(msg.contains("'ONE MORE'") && msg.contains("10000"), qPrintable(msg));

  QVERIFY2(planYAML(*cp, mem, withoutTalkgroup(c1, "MADE UP 7001"), plan, ignored, msg), qPrintable(msg));
  after = apply(mem, plan);
  QMap<int, QByteArray> now = tgHeld(after);
  QCOMPARE(tgText(now.value(7001)), QString("ONE MORE 16770001 1"));
  for (auto it=held.cbegin(); it!=held.cend(); it++)
    if (7001 != it.key())
      QVERIFY2(now.value(it.key()) == *it, qPrintable(QString("talkgroup %1 changed").arg(it.key())));
  QCOMPARE(tgListFault(after, radio), QString());
}

/* The boot password and the switch that turns it on are kept in two places in the radio. A password
 * may be saved and switched off; a write that switches it on locks the owner out. Both are read
 * straight from the memory, so that a fault shared by encoding and decoding can't hide. */
namespace {
const unsigned bootSwitch = 0x02500007, bootPassword = 0x02500620, bootPasswordSize = 8;

/** What a normal write (without --preserve) does: the set-up encoded over what the radio holds. */
struct NormalWrite: public APW {
  static bool write(AnytoneCodeplug &cp, const Memory &mem, const QString &yaml, Memory &after, QString &msg,
                    bool allowed=false) {
    Config config;
    if (! load(yaml, config, msg)) return false;
    ErrorStack err;
    std::unique_ptr<Config> in(cp.preprocess(&config, err));
    Codeplug::Flags flags;
    flags.setAllowBootPassword(allowed);
    Memory encoded;
    if ((! in) || (! encodeOn(cp, mem, in.get(), flags, encoded, err, true))) {
      msg = err.format();
      return false;
    }
    if ((! encoded.contains(bootSwitch & ~0xfu)) || (! encoded.contains(::bootPassword))) {
      msg = "the write leaves out the boot settings";
      return false;
    }
    after = mem;
    for (auto it=encoded.cbegin(); it!=encoded.cend(); it++) after[it.key()] = it.value();
    return true;
  }
};
}

void AnytonePreserveTest::testBootPasswordAndItsSwitch_data() {
  QTest::addColumn<QString>("radio");
  QTest::addColumn<bool>("on");
  QTest::addColumn<QByteArray>("password");
  for (const char *r : {"d868uve", "d878uv", "d878uv2", "d578uv", "d168uv"}) {
    QTest::addRow("%s, saved and off", r) << QString(r) << false << QByteArray("01234567");
    QTest::addRow("%s, short and off", r) << QString(r) << false << QByteArray("0123");
    QTest::addRow("%s, saved and on", r)  << QString(r) << true  << QByteArray("01234567");
    QTest::addRow("%s, none", r)          << QString(r) << false << QByteArray();
  }
}
void AnytonePreserveTest::testBootPasswordAndItsSwitch() {
  QFETCH(QString, radio);
  QFETCH(bool, on);
  QFETCH(QByteArray, password);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0, ignored;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  const QByteArray sw(1, char(on ? 1 : 0));
  const QByteArray pw = password + QByteArray(int(bootPasswordSize)-password.size(), char(0));
  setBytes(mem, bootSwitch, sw);
  setBytes(mem, bootPassword, pw);

  // Read: the switch comes from the radio, not from there being a password.
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  QVERIFY(c0.contains(QString("passwordEnabled: %1").arg(on ? "true" : "false")));

  // Written back as read, and with an unrelated edit: neither changes.
  QString edited = c0;
  QCOMPARE(edited.count("145.6125 MHz"), 2);
  edited.replace("145.6125 MHz", "145.6375 MHz");
  for (const QString &yaml : {c0, edited}) {
    QVERIFY2(NormalWrite::write(*cp, mem, yaml, after, msg), qPrintable(msg));
    QCOMPARE(bytesAt(after, bootSwitch, 1), sw);
    QCOMPARE(bytesAt(after, bootPassword, bootPasswordSize), pw);
  }

  // The same edit with the preserving write.
  APW::Plan plan;
  QVERIFY2(planYAML(*cp, mem, edited, plan, ignored, msg), qPrintable(msg));
  QVERIFY(changed(plan) >= 1);
  after = apply(mem, plan);
  QCOMPARE(bytesAt(after, bootSwitch, 1), sw);
  QCOMPARE(bytesAt(after, bootPassword, bootPasswordSize), pw);

  // Switched the other way on purpose: only the switch changes.
  if (password.isEmpty())
    return;
  QString other = c0;
  other.replace(QString("passwordEnabled: %1").arg(on ? "true" : "false"),
                QString("passwordEnabled: %1").arg(on ? "false" : "true"));
  QVERIFY2(NormalWrite::write(*cp, mem, other, after, msg, true), qPrintable(msg));
  QCOMPARE(bytesAt(after, bootSwitch, 1), QByteArray(1, char(on ? 0 : 1)));
  QCOMPARE(bytesAt(after, bootPassword, bootPasswordSize), pw);
}

/* A stale set-up file may have the boot password on, or hold another one. No write may bring that to a
 * radio unless it was asked for, whichever way the write is made. */
namespace {
/** The write as it's really sent (AnytoneWriteAll), to a radio holding @c mem. */
bool sendAll(AnytoneCodeplug &cp, const APW::Memory &mem, const QString &yaml, bool allowed,
             AnytoneWriteAll::Result &res, QString &msg, const APW::Memory *restore=nullptr) {
  Config config;
  if (! load(yaml, config, msg)) return false;
  ErrorStack err;
  std::unique_ptr<Config> in(cp.preprocess(&config, err));
  const AnytoneWriteAll::Map *map = AnytoneWriteAll::forCodeplug(cp);
  Codeplug::Flags flags;
  flags.setAllowBootPassword(allowed);
  bool ok = in && map && AnytoneWriteAll::build(cp, *map, simulatedRadio(mem), in.get(), flags, res,
                                                QString(), nullptr, err, restore);
  msg = err.format();
  return ok;
}

QByteArray padded(const QByteArray &password) {
  return password + QByteArray(int(bootPasswordSize)-password.size(), char(0));
}

/** @c yaml with the boot password's two lines replaced; a null text leaves the line out. */
QString withBootPassword(const QString &yaml, const QString &on, const QString &password) {
  QString out = yaml, lines;
  out.remove(QRegularExpression("^ *password:.*\\n", QRegularExpression::MultilineOption));
  if (! on.isNull())       lines += "\\1passwordEnabled: " + on + "\n";
  if (! password.isNull()) lines += "\\1password: \"" + password + "\"\n";
  out.replace(QRegularExpression("^( *)passwordEnabled:.*\\n", QRegularExpression::MultilineOption), lines);
  return out;
}

void threeWritableRadios(const std::function<void(const char *)> &add) {
  for (const char *r : {"d878uv2", "d578uv", "d168uv"}) add(r);
}
}

void AnytonePreserveTest::testBootPasswordNeedsConsent_data() {
  QTest::addColumn<QString>("radio");
  QTest::addColumn<int>("held");         // what the radio's switch holds
  QTest::addColumn<QByteArray>("saved"); // and its password
  QTest::addColumn<QString>("on");       // what the file says; null: nothing
  QTest::addColumn<QString>("password");
  QTest::addColumn<bool>("plain");       // goes through without being asked for
  QTest::addColumn<bool>("asked");       // goes through when asked for
  threeWritableRadios([](const char *r) {
    const QByteArray own("01234567"), none;
    const QString yes("true"), no("false");
    QTest::addRow("%s, switched on", r)            << QString(r) << 0 << own  << yes << "01234567" << false << true;
    QTest::addRow("%s, on, with another", r)       << QString(r) << 0 << own  << yes << "7654" << false << true;
    QTest::addRow("%s, on, radio has none", r)     << QString(r) << 0 << none << yes << "7654" << false << true;
    QTest::addRow("%s, another while on", r)       << QString(r) << 1 << own  << yes << "7654" << false << true;
    QTest::addRow("%s, on as it was", r)           << QString(r) << 1 << own  << yes << "01234567" << true << true;
    QTest::addRow("%s, switched off", r)           << QString(r) << 1 << own  << no  << "01234567" << true << true;
    QTest::addRow("%s, switch not in the file", r) << QString(r) << 0 << own  << QString() << "01234567" << true << true;
    QTest::addRow("%s, on, none in the file", r)   << QString(r) << 0 << own  << yes << QString() << false << false;
    QTest::addRow("%s, on, empty", r)              << QString(r) << 0 << own  << yes << "" << false << false;
    QTest::addRow("%s, emptied while on", r)       << QString(r) << 1 << own  << yes << "" << false << false;
    QTest::addRow("%s, on, nine digits", r)        << QString(r) << 0 << own  << yes << "012345678" << false << false;
    QTest::addRow("%s, off, nine digits", r)       << QString(r) << 0 << own  << no  << "012345678" << false << false;
    QTest::addRow("%s, on, letters", r)            << QString(r) << 0 << own  << yes << "12ab" << false << false;
  });
}
void AnytonePreserveTest::testBootPasswordNeedsConsent() {
  QFETCH(QString, radio);
  QFETCH(int, held);
  QFETCH(QByteArray, saved);
  QFETCH(QString, on);
  QFETCH(QString, password);
  QFETCH(bool, plain);
  QFETCH(bool, asked);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory mem, after; QString msg, c0;
  QVERIFY2(makeRadio(*cp, mem, msg), qPrintable(msg));
  setBytes(mem, bootSwitch, QByteArray(1, char(held)));
  setBytes(mem, bootPassword, padded(saved));
  QVERIFY2(readRadio(*cp, mem, c0, msg), qPrintable(msg));
  const QString file = withBootPassword(c0, on, password);
  QCOMPARE(c0.count("passwordEnabled:"), 1);
  QCOMPARE(file.count("passwordEnabled:"), on.isNull() ? 0 : 1);
  QCOMPARE(file.count(" password:"), password.isNull() ? 0 : 1);

  for (bool allowed : {false, true}) {
    const bool want = allowed ? asked : plain;
    AnytoneWriteAll::Result res;
    const bool all = sendAll(*cp, mem, file, allowed, res, msg);
    QVERIFY2(want == all, qPrintable(QString("write everything, asked for %1: %2").arg(allowed).arg(msg)));
    const bool normal = NormalWrite::write(*cp, mem, file, after, msg, allowed);
    QVERIFY2(want == normal, qPrintable(QString("normal write, asked for %1: %2").arg(allowed).arg(msg)));
    if (! want) {
      QVERIFY(res.send.isEmpty());   // nothing to send
      QVERIFY2(msg.contains("boot password"), qPrintable(msg));
      continue;
    }
    const QByteArray sw(1, char("true" == on ? 1 : 0)), pw = padded(password.toLatin1());
    for (const APW::Memory &m : {res.send, res.expected, after}) {
      QCOMPARE(bytesAt(m, bootSwitch, 1), sw);
      QCOMPARE(bytesAt(m, bootPassword, bootPasswordSize), pw);
    }
  }
}

void AnytonePreserveTest::testRestoredBootPasswordNeedsConsent_data() {
  QTest::addColumn<QString>("radio");
  threeWritableRadios([](const char *r) { QTest::newRow(r) << QString(r); });
}
void AnytonePreserveTest::testRestoredBootPasswordNeedsConsent() {
  QFETCH(QString, radio);
  std::unique_ptr<AnytoneCodeplug> cp(makeCodeplug(radio));
  APW::Memory now; QString msg, c0;
  QVERIFY2(makeRadio(*cp, now, msg), qPrintable(msg));
  setBytes(now, bootSwitch, QByteArray(1, char(0)));
  setBytes(now, bootPassword, padded("01234567"));
  QVERIFY2(readRadio(*cp, now, c0, msg), qPrintable(msg));
  APW::Memory on = now, other, off = now;
  setBytes(on, bootSwitch, QByteArray(1, char(1)));
  other = on;
  setBytes(other, bootPassword, padded("7654"));
  setBytes(off, bootPassword, padded("7654"));

  struct { const APW::Memory &radio, &copy; bool plain; } cases[] = {
    {now, on, false}, {now, other, false}, {on, other, false},   // locks the owner out
    {on, on, true}, {on, now, true}, {now, off, true},           // doesn't
  };
  for (const auto &c : cases) {
    for (bool allowed : {false, true}) {
      AnytoneWriteAll::Result res;
      const bool ok = sendAll(*cp, c.radio, c0, allowed, res, msg, &c.copy);
      QVERIFY2((allowed || c.plain) == ok, qPrintable(msg));
      if (! ok) {
        QVERIFY(res.send.isEmpty());
        continue;
      }
      QCOMPARE(bytesAt(res.send, bootSwitch, 1), bytesAt(c.copy, bootSwitch, 1));
      QCOMPARE(bytesAt(res.send, bootPassword, bootPasswordSize), bytesAt(c.copy, bootPassword, bootPasswordSize));
    }
  }
}

QTEST_GUILESS_MAIN(AnytonePreserveTest)
