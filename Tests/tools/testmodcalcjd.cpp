/*
    SPDX-FileCopyrightText: 2026 Jasem Mutlaq <mutlaqja@ikarustech.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "tools/modcalcjd.h"

#include <QDateTime>
#include <QLineEdit>
#include <QLocale>
#include <QTest>

/**
 * The Julian Day calculator shows its numbers in the format of the user's locale, e.g. 2,461,400.75 or 2.461.400,75.
 * It has to understand that format when it reads them back.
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
    // These tests are about number formats, keep the time zone out of them
    qputenv("TZ", "UTC");
}

void TestModCalcJD::cleanup()
{
    QLocale::setDefault(m_DefaultLocale);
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

QTEST_MAIN(TestModCalcJD)

#include "testmodcalcjd.moc"
