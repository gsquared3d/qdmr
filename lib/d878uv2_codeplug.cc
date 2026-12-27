#include "gpssystem.hh"
#include "d878uv2_codeplug.hh"
#include "utils.hh"
#include "channel.hh"
#include "config.h"

#include <QTimeZone>
#include <QtEndian>


/* ******************************************************************************************** *
 * Implementation of D878UV2Codeplug
 * ******************************************************************************************** */
D878UV2Codeplug::D878UV2Codeplug(const QString &label, QObject *parent)
  : D878UVCodeplug(label, parent)
{
  // pass...
}

D878UV2Codeplug::D878UV2Codeplug(QObject *parent)
  : D878UVCodeplug("AnyTone AT-D878UVII Codeplug", parent)
{
  // pass...
}

/* The address of the contact ID<->Index table has changed. Otherwise, everything remains the same. */
unsigned
D878UV2Codeplug::contactIdTable() const {
  return Offset::contactIdTable();
}
