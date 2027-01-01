#include "anytone_preserve.hh"
#include "anytone_codeplug.hh"
#include "config.hh"
#include "logger.hh"

#include <QFile>
#include <QTextStream>
#include <QTemporaryDir>
#include <QSet>
#include <algorithm>
#include <cstring>


namespace {
typedef AnytonePreservingWrite APW;

/** @c size bytes at @c addr; what @c mem doesn't hold reads as blank (0xff). */
QByteArray bytesAt(const APW::Memory &mem, unsigned addr, unsigned size) {
  QByteArray out;
  for (unsigned a=addr-addr%APW::BlockSize; a<addr+size; a+=APW::BlockSize)
    out += mem.value(a, QByteArray(APW::BlockSize, char(0xff)));
  return out.mid(addr%APW::BlockSize, size);
}

/** Replaces bytes, adding blocks filled with @c blank where @c mem has none. */
void setBytes(APW::Memory &mem, unsigned addr, const QByteArray &data, char blank) {
  for (int i=0; i<data.size(); i++) {
    unsigned at = (addr+i)%APW::BlockSize, block = addr+i-at;
    if (! mem.contains(block))
      mem[block] = QByteArray(APW::BlockSize, blank);
    mem[block][int(at)] = data.at(i);
  }
}

uint32_t le32(const QByteArray &data, int at) {
  uint32_t v = 0;
  for (int k=3; k>=0; k--)
    v = (v << 8) | uint8_t(data.at(at+k));
  return v;
}

/** The talkgroup places in use, lowest first. */
QList<unsigned> placesInUse(const APW::Memory &mem, const AnytoneCodeplug::ContactLayout &at) {
  QList<unsigned> places;
  QByteArray bits = bytesAt(mem, at.bitmap, (at.count+7)/8);
  for (unsigned i=0; i<at.count; i++)
    if (! (uint8_t(bits.at(i/8)) & (1 << (i%8))))
      places.append(i);
  return places;
}

/** Talkgroups can't be merged bit by bit: next to one in use, or after the end of a list, the radio
 * may hold anything, and qdmr's encoding of C0 doesn't show it. Marks in @c whole the bytes to be
 * taken from @c e1 as they are:
 *  - the record of a talkgroup the edit adds, and each field it changes in one the radio has;
 *  - if the edit adds or removes any, the list of their order. It is made here, from the radio's
 *    own: those that stay keep their order, new ones come last;
 *  - if that list or a number changes, the sorted list of numbers.
 * Both lists are written up to the end of the longer of old and new, blank after their last entry. */
void mergeContacts(const AnytoneCodeplug::ContactLayout &at, const APW::Memory &orig,
                   const APW::Memory &e0, APW::Memory &e1, APW::Memory &whole)
{
  const unsigned recordSize = AnytoneCodeplug::ContactElement::size();
  auto take = [&whole](unsigned addr, unsigned size) {
    setBytes(whole, addr, QByteArray(int(size), char(1)), char(0));
  };
  auto differ = [&e0, &e1](unsigned addr, unsigned size) {
    return bytesAt(e0, addr, size) != bytesAt(e1, addr, size);
  };

  const QList<unsigned> before = placesInUse(e0, at), after = placesInUse(e1, at);
  const QSet<unsigned> had(before.begin(), before.end()), has(after.begin(), after.end());
  for (unsigned p : after) {
    unsigned addr = at.records + (p/at.perBank)*at.betweenBanks + (p%at.perBank)*recordSize;
    if (! had.contains(p)) {
      take(addr, recordSize);
      continue;
    }
    for (const auto &field : AnytoneCodeplug::ContactElement::wholeFields())
      if (differ(addr+field.first, field.second))
        take(addr+field.first, field.second);
  }

  const unsigned longest = unsigned(std::max(before.size(), after.size()));
  auto blocks = [](unsigned size) { return ((size+APW::BlockSize-1)/APW::BlockSize)*APW::BlockSize; };
  if (before != after) {
    const unsigned size = blocks(4*std::min(longest+1, at.count));
    const QByteArray old = bytesAt(orig, at.order, 4*unsigned(before.size()));
    QList<unsigned> order;
    QSet<unsigned> listed;
    auto list = [&order, &listed](unsigned p) {
      if (listed.contains(p)) return;
      listed.insert(p); order.append(p);
    };
    for (int i=0; i<before.size(); i++) {
      unsigned p = le32(old, 4*i);
      if (had.contains(p) && has.contains(p))
        list(p);
    }
    for (unsigned p : after)
      list(p);
    QByteArray made(int(size), char(0xff));
    for (int i=0; i<order.size(); i++)
      for (int k=0; k<4; k++)
        made[4*i+k] = char((order.at(i) >> (8*k)) & 0xff);
    setBytes(e1, at.order, made, char(0xff));
    take(at.order, size);
  }
  const unsigned size = blocks(8*(longest+1));
  if (differ(at.numbers, size)) {
    setBytes(e1, at.numbers, bytesAt(e1, at.numbers, size), char(0xff));
    take(at.numbers, size);
  }
}
}


bool
AnytonePreservingWrite::readMissing(AnytoneCodeplug &cp, const Reader &read, Memory &mem,
                                    Stats &stats, const ErrorStack &err)
{
  for (int n=0; n<cp.image(0).numElements(); n++) {
    unsigned addr = cp.image(0).element(n).address();
    unsigned size = cp.image(0).element(n).data().size();
    if ((addr % BlockSize) || (size % BlockSize)) {
      errMsg(err) << "Codeplug element at 0x" << QString::number(addr, 16)
                  << " (size " << size << ") is not aligned to " << BlockSize << " bytes.";
      return false;
    }
    // Read contiguous runs of blocks we do not hold yet
    unsigned off = 0;
    while (off < size) {
      if (mem.contains(addr+off)) { off += BlockSize; continue; }
      unsigned start = off;
      while ((off < size) && (! mem.contains(addr+off)))
        off += BlockSize;
      QByteArray buffer(off-start, 0);
      if (! read(addr+start, reinterpret_cast<uint8_t *>(buffer.data()), off-start, err)) {
        errMsg(err) << "Cannot read radio memory at 0x" << QString::number(addr+start, 16) << ".";
        return false;
      }
      for (unsigned b=0; b<(off-start); b+=BlockSize) {
        mem[addr+start+b] = buffer.mid(b, BlockSize);
        stats.blocksRead++;
      }
    }
  }
  fill(cp, mem);
  return true;
}


void
AnytonePreservingWrite::fill(AnytoneCodeplug &cp, const Memory &mem) {
  for (int n=0; n<cp.image(0).numElements(); n++) {
    unsigned addr = cp.image(0).element(n).address();
    unsigned size = cp.image(0).element(n).data().size();
    for (unsigned off=0; off<size; off+=BlockSize) {
      auto it = mem.find(addr+off);
      if (it != mem.end())
        memcpy(cp.data(addr)+off, it->constData(), BlockSize);
    }
  }
}


AnytonePreservingWrite::Memory
AnytonePreservingWrite::dump(AnytoneCodeplug &cp) {
  Memory out;
  cp.image(0).sort();
  for (int n=0; n<cp.image(0).numElements(); n++) {
    unsigned addr = cp.image(0).element(n).address();
    unsigned size = cp.image(0).element(n).data().size();
    for (unsigned off=0; off<size; off+=BlockSize)
      out[addr+off] = QByteArray(reinterpret_cast<const char *>(cp.data(addr)+off), BlockSize);
  }
  return out;
}


bool
AnytonePreservingWrite::encodeOn(AnytoneCodeplug &cp, const Memory &mem, Config *config,
                                 const Codeplug::Flags &flags, Memory &out, const ErrorStack &err,
                                 bool toRadio)
{
  // Same sequence as AnytoneRadio::upload(): bitmaps, then the update areas, then encode.
  cp.clear();
  fill(cp, mem);
  cp.allocateUpdated();
  fill(cp, mem);
  Codeplug::Flags f(flags);
  f.setUpdateCodeplug(true);
  if (! (toRadio ? cp.encodeForWrite(config, f, err) : cp.encode(config, f, err))) {
    errMsg(err) << "Cannot encode codeplug.";
    return false;
  }
  out = dump(cp);
  return true;
}


bool
AnytonePreservingWrite::plan(AnytoneCodeplug &cp, const Reader &read, Config *edited,
                             const Codeplug::Flags &flags, Plan &plan, Stats &stats,
                             const QString &currentYAML, Memory *radioMemory, const ErrorStack &err,
                             bool wholeElements)
{
  plan.clear();
  stats = Stats();
  Memory orig;

  // 1. Read what an update reads (bitmaps, then update areas) and what a decode reads.
  cp.clear();
  if (! readMissing(cp, read, orig, stats, err)) return false;
  cp.allocateUpdated();
  if (! readMissing(cp, read, orig, stats, err)) return false;
  cp.clear();
  fill(cp, orig);
  cp.allocateForDecoding();
  if (! readMissing(cp, read, orig, stats, err)) return false;
  if (radioMemory)
    *radioMemory = orig;
  logDebug() << "Preserving write: read " << stats.blocksRead << " blocks from the radio.";

  // 2. Decode C0 from a codeplug holding exactly the decode areas, as a download does.
  cp.clear();
  fill(cp, orig);
  cp.allocateForDecoding();
  fill(cp, orig);
  Config decoded;
  if (! cp.decode(&decoded, err)) {
    errMsg(err) << "Cannot decode the radio's current codeplug.";
    return false;
  }
  if (! cp.postprocess(&decoded, err)) {
    errMsg(err) << "Cannot post-process the radio's current codeplug.";
    return false;
  }

  // A channel whose talkgroup isn't in use would silently get the next one put into that place.
  const QStringList lost = cp.channelsWithoutContact();
  if (! lost.isEmpty()) {
    QString names = "'" + lost.mid(0, 5).join("', '") + "'";
    if (lost.size() > 5)
      names += QString(" and %1 more").arg(lost.size()-5);
    errMsg(err) << "These channels in the radio name a talkgroup that isn't in its list: " << names
                << ". A new talkgroup could become theirs by accident. Give each of them a talkgroup "
                << "first, for example with the radio's CPS.";
    return false;
  }

  // C0 goes through YAML exactly like the edited file does.
  QTemporaryDir tmp;
  QString c0path = currentYAML.isEmpty() ? tmp.filePath("current.yaml") : currentYAML;
  {
    QFile file(c0path);
    if (! file.open(QIODevice::WriteOnly)) {
      errMsg(err) << "Cannot write '" << c0path << "': " << file.errorString();
      return false;
    }
    QTextStream stream(&file);
    if (! decoded.toYAML(stream, err)) {
      errMsg(err) << "Cannot serialize the radio's current codeplug.";
      return false;
    }
    stream.flush();
    file.close();
  }
  Config c0;
  if (! c0.readYAML(c0path, err)) {
    errMsg(err) << "Cannot re-read the radio's current codeplug.";
    return false;
  }
  Config *c0i = cp.preprocess(&c0, err);
  if (nullptr == c0i) {
    errMsg(err) << "Cannot pre-process the radio's current codeplug.";
    return false;
  }

  // 2b. An edit that doesn't say where the radio's own elements belong would move them (TD-010).
  if (! cp.checkPlaces(c0i, edited, err)) {
    delete c0i;
    return false;
  }

  // 3. Encode C0 and C1 the same way, on top of what the radio holds.
  Memory e0, e1;
  bool ok = encodeOn(cp, orig, c0i, flags, e0, err);
  delete c0i;
  if (! ok) {
    errMsg(err) << "Cannot encode the radio's current codeplug.";
    return false;
  }
  if (! encodeOn(cp, orig, edited, flags, e1, err)) {
    errMsg(err) << "Cannot encode the edited codeplug.";
    return false;
  }

  // The boot password is checked in the bytes to be written too, once they are known (see below).
  typedef AnytoneCodeplug::BootPassword Boot;
  Boot bootNow = bootPassword(orig);
  if (! Boot::checkConfig(edited, bootNow, err))
    return false;

  Memory whole;
  AnytoneCodeplug::ContactLayout contacts;
  if (cp.contactLayout(contacts))
    mergeContacts(contacts, orig, e0, e1, whole);

  // 4. and 5. Merge bit by bit; keep only blocks that change.
  for (auto it=e1.cbegin(); it!=e1.cend(); it++) {
    unsigned addr = it.key();
    const QByteArray &n1 = it.value();
    stats.blocksConsidered++;
    auto o = orig.constFind(addr);
    auto z = e0.constFind(addr);
    bool held = (o != orig.cend());
    QByteArray fin(BlockSize, 0);
    bool anyEdit = false;
    for (unsigned i=0; i<BlockSize; i++) {
      uint8_t e1b = uint8_t(n1.at(i));
      uint8_t d = (z == e0.cend()) ? 0xff : uint8_t(uint8_t(z->at(i)) ^ e1b);
      anyEdit |= (0 != d);
      if (! held)
        fin[i] = char(e1b);
      else
        fin[i] = char((uint8_t(o->at(i)) & ~d) | (e1b & d));
    }
    // 4b. Whole fields (TD-011, D-122): where the edit changes a field holding one value of
    //     several bits, take the whole field from E1, not only the bits that differ. The radio
    //     (or the CPS) may hold leftovers there that qdmr's encoding of C0 does not show.
    unsigned recOff = 0;
    if (held && (z != e0.cend()) && cp.channelRecordOffset(addr, recOff)) {
      for (const auto &field : AnytoneCodeplug::channelWholeFields()) {
        if ((field.offset < recOff) || ((field.offset + field.mask.size()) > (recOff + BlockSize)))
          continue;
        unsigned at = field.offset - recOff;
        bool fieldEdited = false;
        for (int k=0; k<field.mask.size(); k++)
          fieldEdited |= (0 != ((uint8_t(z->at(at+k)) ^ uint8_t(n1.at(at+k))) & uint8_t(field.mask.at(k))));
        if (! fieldEdited)
          continue;
        for (int k=0; k<field.mask.size(); k++) {
          uint8_t m = uint8_t(field.mask.at(k));
          // On top of fin, not the radio's byte: another field may share this byte, and its change
          // is already in fin (TD-020: wide/narrow and power, or both tone modes, edited at once).
          fin[at+k] = char((uint8_t(fin.at(at+k)) & ~m) | (uint8_t(n1.at(at+k)) & m));
        }
        stats.wholeFields++;
      }
    }
    // 4c. Talkgroups (see mergeContacts).
    auto w = whole.constFind(addr);
    if (held && (w != whole.cend()))
      for (unsigned i=0; i<BlockSize; i++)
        if (w->at(i)) fin[i] = n1.at(i);
    if ((! held) && (! anyEdit))
      continue;
    if (held && (o.value() == fin))
      continue;
    Block blk;
    blk.after = fin;
    if (held) {
      blk.before = o.value();
      for (unsigned i=0; i<BlockSize; i++)
        if (blk.before.at(i) != fin.at(i)) stats.bytesChanged++;
    } else {
      stats.blocksNew++;
      stats.bytesChanged += BlockSize;
      logWarn() << "Preserving write: the edit writes block 0x" << QString::number(addr, 16)
                << ", which was not read from the radio.";
    }
    plan[addr] = blk;
  }
  stats.blocksChanged = plan.size();
  if (! checkBootPassword(bootNow, plan, flags, err)) {
    plan.clear();
    return false;
  }

  // 6. Complete each touched memory area with the radio's own bytes (cp holds E1's elements).
  if (wholeElements && (! plan.isEmpty())) {
    Plan extra;
    for (int n=0; n<cp.image(0).numElements(); n++) {
      unsigned addr = cp.image(0).element(n).address();
      unsigned size = cp.image(0).element(n).data().size();
      bool touched = false;
      for (auto it=plan.lowerBound(addr); (it!=plan.end()) && (it.key()<(addr+size)); it++) {
        touched = true; break;
      }
      if (! touched)
        continue;
      for (unsigned off=0; off<size; off+=BlockSize) {
        if (plan.contains(addr+off) || extra.contains(addr+off))
          continue;
        auto o = orig.constFind(addr+off);
        if (o == orig.cend())
          continue; // never write a block the radio didn't give us, unless the edit needs it
        Block blk; blk.before = o.value(); blk.after = o.value();
        extra[addr+off] = blk;
      }
    }
    stats.blocksPadding = extra.size();
    for (auto it=extra.cbegin(); it!=extra.cend(); it++)
      plan[it.key()] = it.value();
  }
  stats.blocksToWrite = plan.size();
  logDebug() << "Preserving write: " << stats.blocksConsidered << " blocks considered, "
             << stats.blocksToWrite << " to write.";
  return true;
}


AnytoneCodeplug::BootPassword
AnytonePreservingWrite::bootPassword(const Memory &mem) {
  typedef AnytoneCodeplug::BootPassword Boot;
  const unsigned sw = Boot::switchAddr(), pw = Boot::passwordAddr();
  Boot b;
  b.sw = mem.value(sw & ~(BlockSize-1)).mid(sw % BlockSize, 1);
  b.password = mem.value(pw & ~(BlockSize-1)).mid(pw % BlockSize, Boot::passwordSize());
  return b;
}


bool
AnytonePreservingWrite::checkBootPassword(const AnytoneCodeplug::BootPassword &now, const Plan &plan,
                                          const Codeplug::Flags &flags, const ErrorStack &err) {
  typedef AnytoneCodeplug::BootPassword Boot;
  Memory changed;
  for (auto it=plan.cbegin(); it!=plan.cend(); it++)
    changed[it.key()] = it->after;
  const Boot sent = bootPassword(changed);   // empty where the plan leaves the radio as it is
  Boot after = now;
  if (! sent.sw.isEmpty()) after.sw = sent.sw;
  if (! sent.password.isEmpty()) after.password = sent.password;
  if ((after.sw == now.sw) && (after.password == now.password))
    return true;
  return Boot::check(now, after, flags.allowBootPassword(), err);
}


bool
AnytonePreservingWrite::writePlanFile(const QString &filename, const Plan &plan, const Stats &stats,
                                      const QString &header, const ErrorStack &err)
{
  QFile file(filename);
  if (! file.open(QIODevice::WriteOnly | QIODevice::Text)) {
    errMsg(err) << "Cannot write plan file '" << filename << "': " << file.errorString();
    return false;
  }
  QTextStream out(&file);
  out << "# Preserving write plan (dmrconf, gsquared3d fork)\n";
  if (! header.isEmpty())
    out << "# " << header << "\n";
  out << "# blocks read: " << stats.blocksRead << "\n"
      << "# blocks considered: " << stats.blocksConsidered << "\n"
      << "# blocks to write: " << stats.blocksToWrite << " (changed: " << stats.blocksChanged
      << ", new: " << stats.blocksNew << ", unchanged area padding: " << stats.blocksPadding << ")\n"
      << "# bytes changed: " << stats.bytesChanged << "\n"
      << "# channel fields taken whole (TD-011): " << stats.wholeFields << "\n"
      << "# address before after\n";
  for (auto it=plan.cbegin(); it!=plan.cend(); it++) {
    if (it->before == it->after)
      continue; // padding: written as the radio has it, not listed
    out << QString("%1").arg(it.key(), 8, 16, QChar('0')) << " "
        << (it->before.isEmpty() ? QString("--") : QString(it->before.toHex())) << " "
        << QString(it->after.toHex()) << "\n";
  }
  out.flush();
  return true;
}


bool
AnytonePreservingWrite::readMemoryFile(const QString &filename, Memory &mem, const ErrorStack &err) {
  QFile file(filename);
  if (! file.open(QIODevice::ReadOnly | QIODevice::Text)) {
    errMsg(err) << "Cannot read memory file '" << filename << "': " << file.errorString();
    return false;
  }
  mem.clear();
  QTextStream in(&file);
  unsigned lineNo = 0;
  while (! in.atEnd()) {
    QString line = in.readLine().trimmed();
    lineNo++;
    if (line.isEmpty() || line.startsWith('#'))
      continue;
    QStringList parts = line.split(' ', Qt::SkipEmptyParts);
    bool ok = false;
    unsigned addr = (parts.size() >= 2) ? parts[0].toUInt(&ok, 16) : 0;
    QByteArray data = (parts.size() >= 2) ? QByteArray::fromHex(parts[1].toLatin1()) : QByteArray();
    if ((! ok) || (BlockSize != unsigned(data.size())) || (addr % BlockSize)) {
      errMsg(err) << "Memory file '" << filename << "', line " << lineNo << ": expected "
                  << "'address data' with " << BlockSize << " bytes of data.";
      return false;
    }
    mem[addr] = data;
  }
  return true;
}


bool
AnytonePreservingWrite::writeMemoryFile(const QString &filename, const Memory &mem, const ErrorStack &err) {
  QFile file(filename);
  if (! file.open(QIODevice::WriteOnly | QIODevice::Text)) {
    errMsg(err) << "Cannot write memory file '" << filename << "': " << file.errorString();
    return false;
  }
  QTextStream out(&file);
  for (auto it=mem.cbegin(); it!=mem.cend(); it++)
    out << QString("%1").arg(it.key(), 8, 16, QChar('0')) << " " << QString(it->toHex()) << "\n";
  out.flush();
  return true;
}


AnytonePreservingWrite::Reader
AnytonePreservingWrite::memoryReader(const Memory &mem) {
  return [mem](unsigned addr, uint8_t *dst, unsigned size, const ErrorStack &err) -> bool {
    for (unsigned off=0; off<size; off+=BlockSize) {
      auto it = mem.constFind(addr+off);
      if (it == mem.cend()) {
        errMsg(err) << "Memory file lacks block 0x" << QString::number(addr+off, 16) << ".";
        return false;
      }
      memcpy(dst+off, it->constData(), BlockSize);
    }
    return true;
  };
}
