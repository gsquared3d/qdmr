#ifndef ANYTONE_PRESERVE_TEST_HH
#define ANYTONE_PRESERVE_TEST_HH

#include <QObject>

/** Tests for the preserving AnyTone write (gsquared3d fork, TD-004 / W-02). Needs no radio:
 * the "radio" is a memory image made by encoding a mixed analog/digital test codeplug. */
class AnytonePreserveTest : public QObject
{
  Q_OBJECT

public:
  explicit AnytonePreserveTest(QObject *parent=nullptr);

private slots:
  void testNoEditWritesNothing_data();
  void testNoEditWritesNothing();
  void testAnalogEditLeavesDigitalAlone_data();
  void testAnalogEditLeavesDigitalAlone();
  void testAddAnalogChannelLeavesDigitalAlone_data();
  void testAddAnalogChannelLeavesDigitalAlone();
  void testZonesKeepTheirPlaces_data();
  void testZonesKeepTheirPlaces();
  void testAPRSOnlyChannelTakesNoSlot_data();
  void testAPRSOnlyChannelTakesNoSlot();
  void testMemoryFileRoundTrip();
  void testWriteMaps_data();
  void testWriteMaps();
  void testWriteAllNoEditSendsRadioOwn_data();
  void testWriteAllNoEditSendsRadioOwn();
  void testWriteAllRestoresImageExactly_data();
  void testWriteAllRestoresImageExactly();
  void testSimplexToSplitAndBack_data();
  void testSimplexToSplitAndBack();
  void testSeveralSettingsAtOnce_data();
  void testSeveralSettingsAtOnce();
  void testScanListsKeepTheirPlaces_data();
  void testScanListsKeepTheirPlaces();
  void testOldFilesCannotMoveAnything_data();
  void testOldFilesCannotMoveAnything();
  void testTalkgroupsKeepTheirPlaces_data();
  void testTalkgroupsKeepTheirPlaces();
  void testNewTalkgroupOverLeftovers_data();
  void testNewTalkgroupOverLeftovers();
  void testChannelWithoutItsTalkgroupIsRefused_data();
  void testChannelWithoutItsTalkgroupIsRefused();
  void testTalkgroupsInFarPlaces_data();
  void testTalkgroupsInFarPlaces();
  void testGapBeforeTheAPRSTalkgroup_data();
  void testGapBeforeTheAPRSTalkgroup();
  void testAPRSOnlyTalkgroupTakesNoPlace_data();
  void testAPRSOnlyTalkgroupTakesNoPlace();
  void testFullTalkgroupList_data();
  void testFullTalkgroupList();
  void testBootPasswordAndItsSwitch_data();
  void testBootPasswordAndItsSwitch();
  void testBootPasswordNeedsConsent_data();
  void testBootPasswordNeedsConsent();
  void testRestoredBootPasswordNeedsConsent_data();
  void testRestoredBootPasswordNeedsConsent();
};

#endif // ANYTONE_PRESERVE_TEST_HH
