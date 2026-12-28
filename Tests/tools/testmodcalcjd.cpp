/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "tools/modcalcjd.h"

#include <QDateTime>
#include <QLineEdit>
#include <QLocale>
#include <QTest>

#include <cmath>

/**
 * The Julian Day calculator shows its numbers in the format of the user's locale, e.g. 2,461,400.75 or 2.461.400,75.
 * It has to understand that format when it reads them back.
 *
 * The Julian Day is defined in UT, so the date and time are in UT too, whatever the time zone of the computer is (bug 530783).
 */
class TestModCalcJD : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanup();
        void testReadBackShownValue_data();
        void testReadBackShownValue();
        void testTypedValue_data();
        void testTypedValue();
        void testInvalidInputIsIgnored_data();
        void testInvalidInputIsIgnored();
        void testNowIsUT_data();
        void testNowIsUT();
        void testDateIsUT_data();
        void testDateIsUT();

    private:
        static void setDateTime(modCalcJD &calculator);
        static void enter(QLineEdit *box, const QString &text);

        // JD 2461400.75, MJD 61400.25
        const QDate m_Date { 2026, 12, 26 };
        const QTime m_Time { 6, 0 };
        const QLocale m_DefaultLocale;
};

void TestModCalcJD::initTestCase()
{
    cleanup();
}

void TestModCalcJD::cleanup()
{
    QLocale::setDefault(m_DefaultLocale);
    // Most tests are about number formats, keep the time zone out of them
    qputenv("TZ", "UTC");
}

void TestModCalcJD::setDateTime(modCalcJD &calculator)
{
    QDateTime dateTime = calculator.DateTimeBox->dateTime();
    dateTime.setDate(QDate(2026, 12, 26));
    dateTime.setTime(QTime(6, 0));
    calculator.DateTimeBox->setDateTime(dateTime);
}

void TestModCalcJD::enter(QLineEdit *box, const QString &text)
{
    box->setText(text);
    QTest::keyClick(box, Qt::Key_Return);
}

void TestModCalcJD::testReadBackShownValue_data()
{
    QTest::addColumn<QString>("locale");

    for (const char *name :
            { "C", "en_US", "en_IN", "nl_NL", "de_DE", "de_CH", "fr_FR", "ar_EG"
            })
        QTest::newRow(name) << QString(name);
}

// Pressing Enter on the number that the calculator itself shows must not change the date
void TestModCalcJD::testReadBackShownValue()
{
    QFETCH(QString, locale);
    QLocale::setDefault(QLocale(locale));

    modCalcJD calculator(nullptr);
    setDateTime(calculator);
    const QString jd = calculator.JDBox->text(), mjd = calculator.ModJDBox->text();

    QTest::keyClick(calculator.JDBox, Qt::Key_Return);
    QCOMPARE(calculator.DateTimeBox->date(), m_Date);
    QCOMPARE(calculator.DateTimeBox->time(), m_Time);
    QCOMPARE(calculator.JDBox->text(), jd);
    QCOMPARE(calculator.ModJDBox->text(), mjd);

    QTest::keyClick(calculator.ModJDBox, Qt::Key_Return);
    QCOMPARE(calculator.DateTimeBox->date(), m_Date);
    QCOMPARE(calculator.DateTimeBox->time(), m_Time);
    QCOMPARE(calculator.JDBox->text(), jd);
    QCOMPARE(calculator.ModJDBox->text(), mjd);
}

void TestModCalcJD::testTypedValue_data()
{
    QTest::addColumn<QString>("locale");
    QTest::addColumn<QString>("jd");
    QTest::addColumn<QString>("mjd");

    QTest::newRow("C") << "C" << "2461400.75" << "61400.25";
    QTest::newRow("en_US grouped") << "en_US" << "2,461,400.75" << "61,400.25";
    QTest::newRow("en_US plain") << "en_US" << "2461400.75" << "61400.25";
    QTest::newRow("nl_NL grouped") << "nl_NL" << "2.461.400,75" << "61.400,25";
    QTest::newRow("nl_NL plain") << "nl_NL" << "2461400,75" << "61400,25";
    // Julian days are often copied from other programs, which use a decimal point
    QTest::newRow("nl_NL decimal point") << "nl_NL" << "2461400.75" << "61400.25";
    QTest::newRow("nl_NL three decimals") << "nl_NL" << "2461400.750" << "61400.250";
    QTest::newRow("surrounding spaces") << "nl_NL" << " 2461400.75 " << " 61400,25 ";
}

void TestModCalcJD::testTypedValue()
{
    QFETCH(QString, locale);
    QFETCH(QString, jd);
    QFETCH(QString, mjd);
    QLocale::setDefault(QLocale(locale));

    {
        modCalcJD calculator(nullptr);
        enter(calculator.JDBox, jd);
        QCOMPARE(calculator.DateTimeBox->date(), m_Date);
        QCOMPARE(calculator.DateTimeBox->time(), m_Time);
    }
    {
        modCalcJD calculator(nullptr);
        enter(calculator.ModJDBox, mjd);
        QCOMPARE(calculator.DateTimeBox->date(), m_Date);
        QCOMPARE(calculator.DateTimeBox->time(), m_Time);
    }
}

void TestModCalcJD::testInvalidInputIsIgnored_data()
{
    QTest::addColumn<QString>("text");

    QTest::newRow("empty") << "";
    QTest::newRow("text") << "today";
    QTest::newRow("two decimal points") << "2461400.7.5";
    QTest::newRow("not a number") << "nan";
    QTest::newRow("infinite") << "inf";
}

// The calculator keeps its date and shows the matching numbers again
void TestModCalcJD::testInvalidInputIsIgnored()
{
    QFETCH(QString, text);
    QLocale::setDefault(QLocale("en_US"));

    modCalcJD calculator(nullptr);
    setDateTime(calculator);
    const QString jd = calculator.JDBox->text(), mjd = calculator.ModJDBox->text();

    for (QLineEdit *box :
            {
                calculator.JDBox, calculator.ModJDBox
            })
    {
        enter(box, text);
        QCOMPARE(calculator.DateTimeBox->date(), m_Date);
        QCOMPARE(calculator.DateTimeBox->time(), m_Time);
        QCOMPARE(calculator.JDBox->text(), jd);
        QCOMPARE(calculator.ModJDBox->text(), mjd);
    }
}

void TestModCalcJD::testNowIsUT_data()
{
    QTest::addColumn<QByteArray>("timeZone");

    for (const char *name :
            { "UTC", "Europe/Amsterdam", "Asia/Kolkata", "America/New_York"
            })
        QTest::newRow(name) << QByteArray(name);
}

void TestModCalcJD::testNowIsUT()
{
    QFETCH(QByteArray, timeZone);
    qputenv("TZ", timeZone);
    QLocale::setDefault(QLocale::c());

    const auto currentJD = []()
    {
        return 2440587.5 + QDateTime::currentMSecsSinceEpoch() / 86400000.0;
    };
    // The numbers are shown with a limited number of decimals
    const double second = 1.0 / 86400;

    modCalcJD calculator(nullptr);
    enter(calculator.JDBox, "2451545.25");

    const double before = currentJD();
    QTest::mouseClick(calculator.NowButton, Qt::LeftButton);
    const double after = currentJD();

    const double jd = calculator.JDBox->text().toDouble(), mjd = calculator.ModJDBox->text().toDouble();
    QVERIFY2(jd > before - second && jd < after + second,
             qPrintable(QString("JD is off by %1 hours").arg((jd - before) * 24)));
    QVERIFY2(std::abs(jd - 2400000.5 - mjd) < second, qPrintable(QString("JD %1, MJD %2").arg(jd, 0, 'f').arg(mjd, 0, 'f')));
}

void TestModCalcJD::testDateIsUT_data()
{
    QTest::addColumn<QByteArray>("timeZone");
    QTest::addColumn<QDate>("date");
    QTest::addColumn<QString>("jd");
    QTest::addColumn<QString>("mjd");

    // One date in winter and one in summer, because of daylight saving time
    for (const char *name :
            { "UTC", "Europe/Amsterdam", "Asia/Kolkata", "America/New_York"
            })
    {
        QTest::addRow("%s winter", name) << QByteArray(name) << QDate(2026, 12, 26) << "2461400.750000" << "61400.250000";
        QTest::addRow("%s summer", name) << QByteArray(name) << QDate(2026, 7, 14) << "2461235.750000" << "61235.250000";
    }
}

// The date and the two numbers must match, whichever of them is entered
void TestModCalcJD::testDateIsUT()
{
    QFETCH(QByteArray, timeZone);
    QFETCH(QDate, date);
    QFETCH(QString, jd);
    QFETCH(QString, mjd);
    qputenv("TZ", timeZone);
    QLocale::setDefault(QLocale::c());

    {
        modCalcJD calculator(nullptr);
        calculator.DateTimeBox->setDate(date);
        calculator.DateTimeBox->setTime(m_Time);
        QCOMPARE(calculator.JDBox->text(), jd);
        QCOMPARE(calculator.ModJDBox->text(), mjd);
    }
    {
        modCalcJD calculator(nullptr);
        enter(calculator.JDBox, jd);
        QCOMPARE(calculator.DateTimeBox->date(), date);
        QCOMPARE(calculator.DateTimeBox->time(), m_Time);
        QCOMPARE(calculator.JDBox->text(), jd);
        QCOMPARE(calculator.ModJDBox->text(), mjd);
    }
    {
        modCalcJD calculator(nullptr);
        enter(calculator.ModJDBox, mjd);
        QCOMPARE(calculator.DateTimeBox->date(), date);
        QCOMPARE(calculator.DateTimeBox->time(), m_Time);
        QCOMPARE(calculator.JDBox->text(), jd);
        QCOMPARE(calculator.ModJDBox->text(), mjd);
    }
}

QTEST_MAIN(TestModCalcJD)

#include "testmodcalcjd.moc"
