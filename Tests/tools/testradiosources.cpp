/*
    SPDX-FileCopyrightText: 2026 KStars Contributors

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "../testhelpers.h"

#include "catalogsdb/catalogsdb.h"
#include "dialogs/addcatalogobject.h"
#include "dialogs/catalogcsvimport.h"
#include "dialogs/catalogobjectlistmodel.h"
#include "dialogs/detaildialog.h"
#include "kstarsdata.h"
#include "printing/detailstable.h"
#include "printing/legend.h"
#include "skyobjects/catalogobject.h"
#include "skyobjects/skyobject.h"
#include "skyqpainter.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextDocument>
#include <QTextStream>

#include <cmath>

/**
 * @brief Regression tests for RADIO_SOURCE flux display, printing, and entry UI (Bug 385327).
 */
class TestRadioSources : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();
        void cleanupTestCase();

        void testDetailDialogRadioFluxDisplay();
        void testDetailsTableRadioFluxAndNoNanMag();
        void testAddCatalogObjectBrightRadioFlux();
        void testCatalogCSVImportRadioWithoutMag();
        void testLegendIncludesRadioSource();
};

void TestRadioSources::initTestCase()
{
    KTEST_BEGIN();

    KStarsData *data = KStarsData::Create();
    QVERIFY(data != nullptr);
    QVERIFY(data->initialize());
}

void TestRadioSources::cleanupTestCase()
{
    KTEST_END();
}

void TestRadioSources::testDetailDialogRadioFluxDisplay()
{
    CatalogObject brightRadio(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 19.9912 }, dms{ 40.7339 },
                              NaN::f, QStringLiteral("Cyg A"), QStringLiteral("Cygnus A"),
                              QStringLiteral("3C 405"), -1, 0.0f, 0.0f, 0.0, 1598.0f);

    DetailDialog dialog(&brightRadio, KStarsData::Instance()->ut(), KStarsData::Instance()->geo(), nullptr);
    auto *magLabel = dialog.findChild<QLabel *>(QStringLiteral("MagLabel"));
    auto *magValue = dialog.findChild<QLabel *>(QStringLiteral("Magnitude"));
    QVERIFY(magLabel != nullptr);
    QVERIFY(magValue != nullptr);

    QVERIFY(magLabel->text().contains(QStringLiteral("Flux")));
    QVERIFY(!magLabel->text().contains(QStringLiteral("(1)")));
    QVERIFY(magValue->text().contains(QStringLiteral("Jy")));
    QVERIFY(!magValue->text().contains(QStringLiteral("obs")));
    QVERIFY(magValue->text().contains(QLocale().toString(1598.0f, 'f', 1)));

    CatalogObject faintPulsar(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 3.5499 }, dms{ 54.5786 },
                              NaN::f, QStringLiteral("PSR B0329+54"), QString(),
                              QStringLiteral("PSR"), -1, 0.0f, 0.0f, 0.0, 0.203f);
    DetailDialog pulsarDialog(&faintPulsar, KStarsData::Instance()->ut(), KStarsData::Instance()->geo(), nullptr);
    auto *pulsarMagVal = pulsarDialog.findChild<QLabel *>(QStringLiteral("Magnitude"));
    QVERIFY(pulsarMagVal != nullptr);
    QVERIFY(pulsarMagVal->text().contains(QLocale().toString(0.203f, 'f', 3)));
    QVERIFY(pulsarMagVal->text().contains(QStringLiteral("Jy")));

    CatalogObject noFluxRadio(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 12.0 }, dms{ 15.0 },
                              NaN::f, QStringLiteral("Unknown Flux Radio"));
    DetailDialog noFluxDialog(&noFluxRadio, KStarsData::Instance()->ut(), KStarsData::Instance()->geo(), nullptr);
    auto *noFluxVal = noFluxDialog.findChild<QLabel *>(QStringLiteral("Magnitude"));
    QVERIFY(noFluxVal != nullptr);
    QCOMPARE(noFluxVal->text(), QStringLiteral("--"));
}

void TestRadioSources::testDetailsTableRadioFluxAndNoNanMag()
{
    CatalogObject radio(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 19.9912 }, dms{ 40.7339 },
                        NaN::f, QStringLiteral("Cyg A"), QStringLiteral("Cygnus A"),
                        QStringLiteral("3C 405"), -1, 0.0f, 0.0f, 0.0, 42.5f);

    DetailsTable table;
    table.createGeneralTable(&radio);
    const QString radioText = table.getDocument()->toPlainText();

    QVERIFY(radioText.contains(QStringLiteral("Flux")));
    QVERIFY(radioText.contains(QLocale().toString(42.5f, 'f', 1)));
    QVERIFY(radioText.contains(QStringLiteral("Jy")));
    QVERIFY(!radioText.contains(QStringLiteral("nan"), Qt::CaseInsensitive));
    QVERIFY(!radioText.contains(QStringLiteral("400 nm")));
    QVERIFY(!radioText.contains(QStringLiteral("obs")));

    CatalogObject noMagGalaxy(CatalogObject::oid{}, SkyObject::GALAXY, dms{ 10.0 }, dms{ 20.0 },
                              NaN::f, QStringLiteral("PGC Test"));
    table.createGeneralTable(&noMagGalaxy);
    const QString galaxyText = table.getDocument()->toPlainText();
    QVERIFY(!galaxyText.contains(QStringLiteral("nan"), Qt::CaseInsensitive));
    QVERIFY(galaxyText.contains(QStringLiteral("--")));
}

void TestRadioSources::testAddCatalogObjectBrightRadioFlux()
{
    CatalogObject radio(CatalogObject::oid{}, SkyObject::RADIO_SOURCE, dms{ 23.39 }, dms{ 58.81 },
                        NaN::f, QStringLiteral("Cas A"), QStringLiteral("Cassiopeia A"),
                        QStringLiteral("3C 461"), -1, 5.0f, 5.0f, 0.0, 2720.0f);

    AddCatalogObject dialog(nullptr, radio);
    auto *fluxSpin = dialog.findChild<QDoubleSpinBox *>(QStringLiteral("flux"));
    QVERIFY(fluxSpin != nullptr);
    QVERIFY(fluxSpin->isEnabled());
    QVERIFY(fluxSpin->maximum() >= 10000.0);
    QVERIFY(fluxSpin->suffix().contains(QStringLiteral("Jy")));
    QCOMPARE(dialog.get_object().flux(), 2720.0f);
}

void TestRadioSources::testCatalogCSVImportRadioWithoutMag()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString csvPath = tempDir.filePath(QStringLiteral("radio_sample.csv"));
    {
        QFile csvFile(csvPath);
        QVERIFY(csvFile.open(QIODevice::WriteOnly | QIODevice::Text));
        QTextStream out(&csvFile);
        out << "# Sample radio sources\n";
        out << "Name,RA,Dec,Type,Flux\n";
        out << "3C 405,19:59:28.3,+40:44:02,Radio,1598.0\n";
        out << "PSR B0329+54,03:32:59.4,+54:34:43,Radio,0.203\n";
    }

    CatalogCSVImport importer;
    QVERIFY(importer.loadFile(csvPath));

    auto *mappingGroup = importer.findChild<QGroupBox *>(QStringLiteral("column_mapping"));
    QVERIFY(mappingGroup != nullptr);
    auto *mappingLayout = qobject_cast<QFormLayout *>(mappingGroup->layout());
    QVERIFY(mappingLayout != nullptr);
    QCOMPARE(mappingLayout->rowCount(), 11);

    auto comboAt = [mappingLayout](int row) -> QComboBox *
    {
        auto *item = mappingLayout->itemAt(row, QFormLayout::FieldRole);
        return item ? qobject_cast<QComboBox *>(item->widget()) : nullptr;
    };

    // Field order in CatalogCSVImport:
    // 0:Type, 1:RA, 2:Dec, 3:Magnitude, 4:Name, 5:Long Name, 6:Identifier,
    // 7:Major Axis, 8:Minor Axis, 9:Position Angle, 10:Flux
    QComboBox *typeCombo = comboAt(0);
    QComboBox *raCombo   = comboAt(1);
    QComboBox *decCombo  = comboAt(2);
    QComboBox *magCombo  = comboAt(3);
    QComboBox *nameCombo = comboAt(4);
    QComboBox *fluxCombo = comboAt(10);
    QVERIFY(typeCombo && raCombo && decCombo && magCombo && nameCombo && fluxCombo);

    // Magnitude must be ignorable (data == -2).
    const int magIgnoreIdx = magCombo->findData(-2);
    QVERIFY(magIgnoreIdx >= 0);
    magCombo->setCurrentIndex(magIgnoreIdx);

    // Flux must offer all 5 CSV columns (specifically last column index 4), not truncate to 4.
    const int fluxColIdx = fluxCombo->findData(4);
    QVERIFY(fluxColIdx >= 0);

    const int nameColIdx = nameCombo->findData(0);
    const int raColIdx   = raCombo->findData(1);
    const int decColIdx  = decCombo->findData(2);
    const int typeIgnoreIdx = typeCombo->findData(-2);
    QVERIFY(nameColIdx >= 0 && raColIdx >= 0 && decColIdx >= 0 && typeIgnoreIdx >= 0);

    nameCombo->setCurrentIndex(nameColIdx);
    raCombo->setCurrentIndex(raColIdx);
    decCombo->setCurrentIndex(decColIdx);
    typeCombo->setCurrentIndex(typeIgnoreIdx);
    fluxCombo->setCurrentIndex(fluxColIdx);

    auto *typeTable = importer.findChild<QTableWidget *>(QStringLiteral("type_table"));
    QVERIFY(typeTable != nullptr);
    QVERIFY(typeTable->rowCount() >= 1);
    auto *typeCellWidget = typeTable->cellWidget(0, 1);
    QVERIFY(typeCellWidget != nullptr);
    auto *defaultTypeCombo = typeCellWidget->findChild<QComboBox *>();
    QVERIFY(defaultTypeCombo != nullptr);
    const int radioIdx = defaultTypeCombo->findData(static_cast<int>(SkyObject::RADIO_SOURCE));
    QVERIFY(radioIdx >= 0);
    defaultTypeCombo->setCurrentIndex(radioIdx);

    auto *buttonBox = importer.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
    QVERIFY(buttonBox != nullptr);
    QPushButton *okBtn = buttonBox->button(QDialogButtonBox::Ok);
    QVERIFY(okBtn != nullptr);
    okBtn->click();

    const auto &imported = importer.get_objects();
    QCOMPARE(imported.size(), std::size_t(2));
    QCOMPARE(imported[0].name(), QStringLiteral("3C 405"));
    QCOMPARE(imported[0].type(), static_cast<int>(SkyObject::RADIO_SOURCE));
    QVERIFY(std::isnan(imported[0].mag()));
    QVERIFY(qFuzzyCompare(imported[0].flux(), 1598.0f));
    QCOMPARE(imported[1].name(), QStringLiteral("PSR B0329+54"));
    QVERIFY(std::isnan(imported[1].mag()));
    QVERIFY(qFuzzyCompare(imported[1].flux(), 0.203f));

    CatalogObjectListModel model(nullptr, imported);
    QCOMPARE(model.data(model.index(0, 3), Qt::DisplayRole).toString(), QStringLiteral("--"));

    const QString dbPath = tempDir.filePath(QStringLiteral("radio_test.kscat"));
    CatalogsDB::DBManager manager(dbPath);
    const int catId = manager.find_suitable_catalog_id();
    const auto regRes = manager.register_catalog(catId, QStringLiteral("Test Radio CSV"), true, true, 1.0);
    QVERIFY2(regRes.first, qPrintable(regRes.second));
    const auto addRes = manager.add_objects(catId, imported);
    QVERIFY2(addRes.first, qPrintable(addRes.second));

    const auto stored = manager.get_objects_by_type(SkyObject::RADIO_SOURCE);
    QCOMPARE(stored.size(), std::size_t(2));
}

void TestRadioSources::testLegendIncludesRadioSource()
{
    Legend legend8(Legend::LO_HORIZONTAL, Legend::LP_FLOATING);
    legend8.setType(Legend::LT_SYMBOLS_ONLY);
    const QSize symSize = legend8.calculateSize();
    QVERIFY(symSize.width() > 0 && symSize.height() > 0);
    QCOMPARE(symSize.width(), 8 * legend8.getXSymbolSpacing());

    // Paint both LT_SYMBOLS_ONLY and vertical LT_FULL via SkyQPainter(QPaintDevice *)
    // to ensure all 8 symbols (including Radio Source) render cleanly within calculated bounds.
    QImage symImg(symSize + QSize(20, 20), QImage::Format_ARGB32_Premultiplied);
    symImg.fill(Qt::transparent);
    {
        SkyQPainter painter(&symImg);
        QVERIFY(painter.QPainter::begin(&symImg));
        legend8.paintLegend(&painter);
        painter.end();
    }
    const QImage blankSym(symImg.size(), QImage::Format_ARGB32_Premultiplied);
    QImage blankFilled = blankSym;
    blankFilled.fill(Qt::transparent);
    QVERIFY(symImg != blankFilled);

    Legend vertFull(Legend::LO_VERTICAL, Legend::LP_FLOATING);
    vertFull.setType(Legend::LT_FULL);
    const QSize fullSize = vertFull.calculateSize();
    QVERIFY(fullSize.height() > symSize.height());

    QImage fullImg(fullSize + QSize(20, 20), QImage::Format_ARGB32_Premultiplied);
    fullImg.fill(Qt::transparent);
    {
        SkyQPainter painter(&fullImg);
        QVERIFY(painter.QPainter::begin(&fullImg));
        vertFull.paintLegend(&painter);
        painter.end();
    }
    QImage blankFull(fullImg.size(), QImage::Format_ARGB32_Premultiplied);
    blankFull.fill(Qt::transparent);
    QVERIFY(fullImg != blankFull);
}

QTEST_MAIN(TestRadioSources)

#include "testradiosources.moc"
