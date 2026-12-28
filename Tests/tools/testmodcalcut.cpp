/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "dialogs/locationdialog.h"
#include "geolocation.h"
#include "kstarsdata.h"
#include "tools/modcalcaltaz.h"
#include "tools/modcalcapcoord.h"
#include "tools/modcalceclipticcoords.h"
#include "tools/modcalcplanets.h"
#include "tools/modcalcvlsr.h"

#include <QListWidget>
#include <QTest>
#include <QTimer>
#include <QTimeZone>

#include <cmath>

/**
 * The calculators with a date and time work in UT, except for the sidereal time one. Their results must depend neither
 * on the time zone of the computer nor on how it relates to the time zone of the KStars location.
 */
class TestModCalcUT : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();
        void init();

        void testPlanets_data();
        void testPlanets();
        void testVlsr_data();
        void testVlsr();
        void testApparentCoordinates_data();
        void testApparentCoordinates();
        void testEcliptic_data();
        void testEcliptic();
        void testHorizontal_data();
        void testHorizontal();
        void testHorizontalLocationChange();

    private:
        static void addTimeZones();
        static void enter(QWidget *box);
        static bool isNow(const QDate &date, const QTime &time);
        bool isSimulationTime(const QDateTimeEdit *box) const;
        static bool isNear(dmsBox *box, double degrees, double tolerance = 0.02);

        // The time that is entered, and that the simulation clock shows. It is already the 27th in India.
        const QDate m_Date { 2026, 12, 26 };
        const QTime m_Time { 20, 0 };
        TimeZoneRule m_NoDST;
};

void TestModCalcUT::initTestCase()
{
    // Installs the data files the planets need.
    KTEST_BEGIN();

    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestModCalcUT::cleanupTestCase()
{
    KTEST_END();
}

void TestModCalcUT::init()
{
    // An observatory in India, which is not where the computer of most test rows is
    KStarsData *data = KStarsData::Instance();
    data->setLocation(GeoLocation(dms(77.2), dms(28.6), "Observatory", "", "", 5.5, &m_NoDST));
    data->changeDateTime(KStarsDateTime(m_Date, m_Time));
}

void TestModCalcUT::addTimeZones()
{
    QTest::addColumn<QByteArray>("timeZone");

    for (const char *name :
            { "UTC", "Europe/Amsterdam", "Asia/Kolkata", "America/New_York"
            })
        QTest::newRow(name) << QByteArray(name);
}

void TestModCalcUT::enter(QWidget *box)
{
    QTest::keyClick(box, Qt::Key_Return);
}

// The date and time are the current ones in UT
bool TestModCalcUT::isNow(const QDate &date, const QTime &time)
{
    const qint64 seconds = QDateTime(date, time, QTimeZone::utc()).secsTo(QDateTime::currentDateTimeUtc());
    if (std::abs(seconds) < 60)
        return true;
    qWarning() << "Off by" << -seconds / 3600.0 << "hours";
    return false;
}

// The simulation clock keeps the time as a floating point Julian Day, which can be off by a millisecond
bool TestModCalcUT::isSimulationTime(const QDateTimeEdit *box) const
{
    const QTimeZone utc = QTimeZone::utc();
    const qint64 ms = QDateTime(m_Date, m_Time, utc).msecsTo(QDateTime(box->date(), box->time(), utc));
    if (std::abs(ms) < 1000)
        return true;
    qWarning() << "Off by" << ms / 3600000.0 << "hours";
    return false;
}

bool TestModCalcUT::isNear(dmsBox *box, double degrees, double tolerance)
{
    const double value = box->createDms().Degrees();
    if (std::abs(value - degrees) < tolerance)
        return true;
    qWarning() << box->objectName() << "shows" << value << "degrees instead of" << degrees;
    return false;
}

void TestModCalcUT::testPlanets_data()
{
    addTimeZones();
}

void TestModCalcUT::testPlanets()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);

    modCalcPlanets calculator(nullptr);
    QVERIFY(isNow(calculator.DateTimeBox->date(), calculator.DateTimeBox->time()));
    QVERIFY(isNow(calculator.DateBoxBatch->date(), calculator.UTBoxBatch->time()));

    // The Moon moves fast enough to show an error of a few minutes
    calculator.PlanetComboBox->setCurrentIndex(8);
    calculator.DateTimeBox->setDate(m_Date);
    calculator.DateTimeBox->setTime(m_Time);
    QVERIFY(isNear(calculator.RABox, 137.193));
    QVERIFY(isNear(calculator.DecBox, 16.987));
    QVERIFY(isNear(calculator.AzBox, 111.793));
    QVERIFY(isNear(calculator.AltBox, 64.549));
}

void TestModCalcUT::testVlsr_data()
{
    addTimeZones();
}

void TestModCalcUT::testVlsr()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);

    modCalcVlsr calculator(nullptr);
    QVERIFY(isNow(calculator.Date->date(), calculator.Date->time()));

    calculator.RA->setText("10 00 00");
    calculator.Dec->setText("10 00 00");
    calculator.VLSR->setText("0");
    calculator.Date->setDate(m_Date);
    calculator.Date->setTime(m_Time);
    enter(calculator.VLSR);
    QVERIFY2(std::abs(calculator.VGeo->text().toDouble() + 17.178) < 0.005, qPrintable(calculator.VGeo->text()));
    QVERIFY2(std::abs(calculator.VTopo->text().toDouble() + 17.423) < 0.005, qPrintable(calculator.VTopo->text()));

    QTest::mouseClick(calculator.NowButton, Qt::LeftButton);
    QVERIFY(isNow(calculator.Date->date(), calculator.Date->time()));
}

void TestModCalcUT::testApparentCoordinates_data()
{
    addTimeZones();
}

void TestModCalcUT::testApparentCoordinates()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);

    modCalcApCoord calculator(nullptr);
    QVERIFY(isNow(calculator.Date->date(), calculator.UT->time()));

    calculator.Date->setDate(m_Date);
    calculator.UT->setTime(m_Time);
    QTest::mouseClick(calculator.NowButton, Qt::LeftButton);
    QVERIFY(isNow(calculator.Date->date(), calculator.UT->time()));
}

void TestModCalcUT::testEcliptic_data()
{
    addTimeZones();
}

void TestModCalcUT::testEcliptic()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);

    // Starts with the time of the simulation clock
    modCalcEclCoords calculator(nullptr);
    QVERIFY(isSimulationTime(calculator.DateTime));

    calculator.RA->setText("05 00 00");
    calculator.Dec->setText("20 00 00");
    enter(calculator.RA);
    QVERIFY(isNear(calculator.EcLong, 75.908));
    QVERIFY(isNear(calculator.EcLat, -2.705));

    QTest::mouseClick(calculator.NowButton, Qt::LeftButton);
    QVERIFY(isNow(calculator.DateTime->date(), calculator.DateTime->time()));
}

void TestModCalcUT::testHorizontal_data()
{
    addTimeZones();
}

void TestModCalcUT::testHorizontal()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);

    // Starts with the time of the simulation clock
    modCalcAltAz calculator(nullptr);
    QVERIFY(isSimulationTime(calculator.DateTime));

    calculator.RA->setText("05 00 00");
    calculator.Dec->setText("20 00 00");
    enter(calculator.RA);
    QVERIFY(isNear(calculator.Az, 264.371));
    QVERIFY(isNear(calculator.Alt, 54.883));

    // And back
    calculator.RA->setText("00 00 00");
    enter(calculator.Alt);
    QVERIFY(isNear(calculator.RA, 75));
    QVERIFY(isNear(calculator.Dec, 20));

    QTest::mouseClick(calculator.NowButton, Qt::LeftButton);
    QVERIFY(isNow(calculator.DateTime->date(), calculator.DateTime->time()));
}

// A new location has another sidereal time
void TestModCalcUT::testHorizontalLocationChange()
{
    qputenv("TZ", "UTC");

    // On the same latitude, a quarter turn to the west
    const QString name = QStringLiteral("Test Site West");
    KStarsData::Instance()->getGeoList().append(new GeoLocation(dms(77.2 - 90), dms(28.6), name, "", "", 0, &m_NoDST));

    modCalcAltAz calculator(nullptr);
    calculator.RA->setText("05 00 00");
    calculator.Dec->setText("20 00 00");
    enter(calculator.RA);
    QVERIFY(isNear(calculator.Alt, 54.883));

    bool selected = false;
    QTimer::singleShot(0, this, [&]()
    {
        auto *dialog = qobject_cast<LocationDialog *>(QApplication::activeModalWidget());
        if (dialog == nullptr)
            return;
        auto *cities = dialog->findChild<QListWidget *>("GeoBox");
        for (int i = 0; cities != nullptr && i < cities->count(); i++)
        {
            if (cities->item(i)->text().startsWith(name))
            {
                cities->setCurrentRow(i);
                selected = dialog->selectedCity() != nullptr;
            }
        }
        dialog->done(selected ? QDialog::Accepted : QDialog::Rejected);
    });
    QTest::mouseClick(calculator.LocationButton, Qt::LeftButton);
    QVERIFY(selected);
    QVERIFY(calculator.LocationButton->text().startsWith(name));

    SkyPoint expected(dms(75.0), dms(20.0));
    const dms LST(KStarsDateTime(m_Date, m_Time).gst().Degrees() + 77.2 - 90);
    const dms latitude(28.6);
    expected.EquatorialToHorizontal(&LST, &latitude);
    QVERIFY(isNear(calculator.Alt, expected.alt().Degrees()));
    QVERIFY(isNear(calculator.Az, expected.az().Degrees()));
}

QTEST_MAIN(TestModCalcUT)

#include "testmodcalcut.moc"
