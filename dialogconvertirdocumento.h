/**
 * @file dialogconvertirdocumento.h
 * @brief Declaración del diálogo para convertir o editar facturas y albaranes de compra.
 */

#ifndef DIALOGCONVERTIRDOCUMENTO_H
#define DIALOGCONVERTIRDOCUMENTO_H

#include <QDialog>
#include <QString>
#include <QDate>

namespace Ui {
class DialogConvertirDocumento;
}

/**
 * @class DialogConvertirDocumento
 * @brief Permite revisar y ajustar número, fechas, importes, estado de pago y notas al convertir o editar una factura o albarán.
 */
class DialogConvertirDocumento : public QDialog
{
    Q_OBJECT

public:
    enum ModoConversion {
        FacturaAAlbaran,
        AlbaranAFactura,
        EditarFactura,
        EditarAlbaran
    };

    /**
     * @brief Constructor del diálogo de conversión/edición.
     * @param modo Indica si se convierte o edita una factura o albarán.
     * @param nDoc Número original del documento.
     * @param nombreProveedor Nombre comercial o razón social del proveedor.
     * @param idProveedor Identificador del proveedor.
     * @param totalBase Base imponible del documento.
     * @param totalIva Importe de IVA del documento.
     * @param totalRe Importe de Recargo de Equivalencia del documento.
     * @param total Importe total del documento.
     * @param fecha Fecha del documento en formato yyyy-MM-dd.
     * @param vencimiento Fecha de vencimiento en formato yyyy-MM-dd (aplicable si es factura).
     * @param pagada Estado de pago (0 o 1, aplicable a facturas).
     * @param notas Observaciones registradas en el documento.
     * @param parent Widget padre.
     */
    explicit DialogConvertirDocumento(ModoConversion modo,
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
                                     QWidget *parent = nullptr);
    ~DialogConvertirDocumento();

    QString getNuevoNDoc() const;
    QString getNuevaFecha() const;
    QString getNuevoVencimiento() const;
    int getPagada() const;
    QString getNuevasNotas() const;
    double getNuevoTotalBase() const;
    double getNuevoTotalIva() const;
    double getNuevoTotalRe() const;
    double getNuevoTotal() const;

private slots:
    void on_buttonBox_accepted();
    void recalcularTotal();

private:
    Ui::DialogConvertirDocumento *ui;
    ModoConversion m_modo;
    QString m_nDocOriginal;
    QString m_nombreProveedor;
    QString m_idProveedor;

    QString m_nuevoNDoc;
    QString m_nuevaFecha;
    QString m_nuevoVencimiento;
    int m_pagada;
    QString m_nuevasNotas;
    double m_totalBase;
    double m_totalIva;
    double m_totalRe;
    double m_total;
};

#endif // DIALOGCONVERTIRDOCUMENTO_H
