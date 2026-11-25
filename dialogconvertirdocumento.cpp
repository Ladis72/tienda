/**
 * @file dialogconvertirdocumento.cpp
 * @brief Implementación del diálogo para convertir o editar facturas y albaranes de compra.
 */

#include "dialogconvertirdocumento.h"
#include "ui_dialogconvertirdocumento.h"
#include <QMessageBox>
#include <QPushButton>

DialogConvertirDocumento::DialogConvertirDocumento(ModoConversion modo,
                                                   const QString &nDoc,
                                                   const QString &nombreProveedor,
                                                   const QString &idProveedor,
                                                   double totalBase,
                                                   double totalIva,
                                                   double totalRe,
                                                   double total,
                                                   const QString &fecha,
                                                   const QString &vencimiento,
                                                   int pagada,
                                                   const QString &notas,
                                                   QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::DialogConvertirDocumento)
    , m_modo(modo)
    , m_nDocOriginal(nDoc)
    , m_nombreProveedor(nombreProveedor)
    , m_idProveedor(idProveedor)
    , m_pagada(pagada)
    , m_totalBase(totalBase)
    , m_totalIva(totalIva)
    , m_totalRe(totalRe)
    , m_total(total)
{
    ui->setupUi(this);

    bool esFacturaDestino = (m_modo == AlbaranAFactura || m_modo == EditarFactura);
    bool esEdicion = (m_modo == EditarFactura || m_modo == EditarAlbaran);

    // Configuración de textos y campos según modo (conversión o edición directa)
    if (m_modo == FacturaAAlbaran) {
        setWindowTitle(tr("Convertir Factura en Albarán"));
        ui->lblTipoDoc->setText(tr("Factura de Compra"));
        ui->lblNuevoNDoc->setText(tr("Nuevo Nº Albarán:"));
        ui->groupBoxNuevo->setTitle(tr("Datos del Nuevo Albarán"));
        ui->lblAdvertencia->setText(tr("Nota: La factura se eliminará y pasará a registrarse como un albarán independiente no facturado."));
        if (QPushButton *btnOk = ui->buttonBox->button(QDialogButtonBox::Ok)) {
            btnOk->setText(tr("Convertir a Albarán"));
        }
    } else if (m_modo == AlbaranAFactura) {
        setWindowTitle(tr("Convertir Albarán en Factura"));
        ui->lblTipoDoc->setText(tr("Albarán de Compra"));
        ui->lblNuevoNDoc->setText(tr("Nuevo Nº Factura:"));
        ui->groupBoxNuevo->setTitle(tr("Datos de la Nueva Factura"));
        ui->lblAdvertencia->setText(tr("Nota: El albarán se eliminará y pasará a registrarse directamente como una factura de compra."));
        if (QPushButton *btnOk = ui->buttonBox->button(QDialogButtonBox::Ok)) {
            btnOk->setText(tr("Convertir a Factura"));
        }
    } else if (m_modo == EditarFactura) {
        setWindowTitle(tr("Editar Datos de Factura"));
        ui->lblTipoDoc->setText(tr("Factura de Compra"));
        ui->lblNuevoNDoc->setText(tr("Nº Factura:"));
        ui->groupBoxNuevo->setTitle(tr("Datos Editables de la Factura"));
        ui->lblAdvertencia->setText(tr("Nota: Si modifica el número de factura, se actualizará también en los pedidos, líneas y albaranes agrupados asociados."));
        if (QPushButton *btnOk = ui->buttonBox->button(QDialogButtonBox::Ok)) {
            btnOk->setText(tr("Guardar Cambios"));
        }
    } else {
        setWindowTitle(tr("Editar Datos de Albarán"));
        ui->lblTipoDoc->setText(tr("Albarán de Compra"));
        ui->lblNuevoNDoc->setText(tr("Nº Albarán:"));
        ui->groupBoxNuevo->setTitle(tr("Datos Editables del Albarán"));
        ui->lblAdvertencia->setText(tr("Nota: Si modifica el número de albarán, se actualizará también en los pedidos y líneas asociados."));
        if (QPushButton *btnOk = ui->buttonBox->button(QDialogButtonBox::Ok)) {
            btnOk->setText(tr("Guardar Cambios"));
        }
    }

    // Mostrar u ocultar vencimiento, pagada e importes según corresponda
    ui->lblVencimiento->setVisible(esFacturaDestino);
    ui->dateEditVencimiento->setVisible(esFacturaDestino);
    ui->checkBoxPagada->setVisible(esFacturaDestino);
    ui->lblImportes->setVisible(esEdicion);
    ui->spinBoxBase->setVisible(esEdicion);
    ui->spinBoxIva->setVisible(esEdicion);
    ui->spinBoxRe->setVisible(esEdicion);
    ui->spinBoxTotal->setVisible(esEdicion);

    // Llenar información del documento original
    ui->lblProveedor->setText(m_nombreProveedor.isEmpty() ? tr("(Sin proveedor asignado)") : m_nombreProveedor);
    ui->lblNDocOriginal->setText(m_nDocOriginal);
    ui->lblTotal->setText(QString("%1 €  (Base: %2 €, IVA: %3 €, RE: %4 €)")
                              .arg(QString::number(total, 'f', 2),
                                   QString::number(totalBase, 'f', 2),
                                   QString::number(totalIva, 'f', 2),
                                   QString::number(totalRe, 'f', 2)));

    // Precargar campos editables
    ui->lineEditNuevoNDoc->setText(m_nDocOriginal);

    // Fechas en formato obligatorio "yyyy-MM-dd"
    QDate fechaDoc = QDate::fromString(fecha, "yyyy-MM-dd");
    if (!fechaDoc.isValid()) {
        fechaDoc = QDate::currentDate();
    }
    ui->dateEditFecha->setDisplayFormat("yyyy-MM-dd");
    ui->dateEditFecha->setDate(fechaDoc);

    if (esFacturaDestino) {
        QDate fechaVenc = QDate::fromString(vencimiento, "yyyy-MM-dd");
        if (!fechaVenc.isValid()) {
            fechaVenc = fechaDoc.addDays(30);
        }
        ui->dateEditVencimiento->setDisplayFormat("yyyy-MM-dd");
        ui->dateEditVencimiento->setDate(fechaVenc);
        ui->checkBoxPagada->setChecked(pagada == 1);
    }

    // Precargar importes y conectar recálculo automático de Total al modificar Base/IVA/RE
    ui->spinBoxBase->setValue(totalBase);
    ui->spinBoxIva->setValue(totalIva);
    ui->spinBoxRe->setValue(totalRe);
    ui->spinBoxTotal->setValue(total);

    if (esEdicion) {
        connect(ui->spinBoxBase, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, &DialogConvertirDocumento::recalcularTotal);
        connect(ui->spinBoxIva, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, &DialogConvertirDocumento::recalcularTotal);
        connect(ui->spinBoxRe, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, &DialogConvertirDocumento::recalcularTotal);
    }

    ui->lineEditNotas->setText(notas);
}

DialogConvertirDocumento::~DialogConvertirDocumento()
{
    delete ui;
}

void DialogConvertirDocumento::recalcularTotal()
{
    double suma = ui->spinBoxBase->value() + ui->spinBoxIva->value() + ui->spinBoxRe->value();
    ui->spinBoxTotal->setValue(suma);
}

void DialogConvertirDocumento::on_buttonBox_accepted()
{
    QString nuevoNumero = ui->lineEditNuevoNDoc->text().trimmed();
    if (nuevoNumero.isEmpty()) {
        QMessageBox::warning(this, tr("Dato obligatorio"),
                             tr("Debe especificar un número para el documento."));
        ui->lineEditNuevoNDoc->setFocus();
        return;
    }

    m_nuevoNDoc = nuevoNumero;
    m_nuevaFecha = ui->dateEditFecha->date().toString("yyyy-MM-dd");
    m_nuevoVencimiento = ui->dateEditVencimiento->date().toString("yyyy-MM-dd");
    m_pagada = ui->checkBoxPagada->isChecked() ? 1 : 0;
    m_nuevasNotas = ui->lineEditNotas->text().trimmed();
    m_totalBase = ui->spinBoxBase->value();
    m_totalIva = ui->spinBoxIva->value();
    m_totalRe = ui->spinBoxRe->value();
    m_total = ui->spinBoxTotal->value();

    accept();
}

QString DialogConvertirDocumento::getNuevoNDoc() const { return m_nuevoNDoc; }
QString DialogConvertirDocumento::getNuevaFecha() const { return m_nuevaFecha; }
QString DialogConvertirDocumento::getNuevoVencimiento() const { return m_nuevoVencimiento; }
int DialogConvertirDocumento::getPagada() const { return m_pagada; }
QString DialogConvertirDocumento::getNuevasNotas() const { return m_nuevasNotas; }
double DialogConvertirDocumento::getNuevoTotalBase() const { return m_totalBase; }
double DialogConvertirDocumento::getNuevoTotalIva() const { return m_totalIva; }
double DialogConvertirDocumento::getNuevoTotalRe() const { return m_totalRe; }
double DialogConvertirDocumento::getNuevoTotal() const { return m_total; }
