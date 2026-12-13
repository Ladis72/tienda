#include "totalizar.h"
#include "ui_totalizar.h"
#include <cmath>

totalizar::totalizar(QString datos, double vale, QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::totalizar)
{
    ui->setupUi(this);
    valeUsado = false;
    ui->lineEditImporte->setText(datos);
    total = ui->lineEditImporte->text().toDouble()
            * (100 - ui->lineEditDescuento->text().toDouble()) / 100;
    ui->lineEditTotal->setText(QString::number(total));
    descuento = 0;
    base = new baseDatos();
    fpago = base->fpago(QSqlDatabase::database(conf->getConexionLocal()));

    while (fpago.next()) {
        ui->comboBox->addItem(fpago.value(1).toString(), fpago.value(0).toInt());
    }
    
    if (ui->comboBox->count() > 0) {
        efectivo = ui->comboBox->currentText();
        formaPago = ui->comboBox->currentData().toInt();
    } else {
        efectivo = "Sin asignar";
        formaPago = 0;
    }
    facturacion = "0";
    ticket = false;
    factura = false;
    noTicketRegalo = false; // Por defecto se imprime el regalo
    entrega = 0;
    cambio = 0;
    cantVale = vale;
    qDebug() << cantVale;
    if (cantVale > 0) {
        ui->checkBoxVale->setChecked(true);
        ui->lineEditVale->setText(QString::number(cantVale));
        valeUsado = true;
        total = ui->lineEditImporte->text().toDouble()
                    * (100 - ui->lineEditDescuento->text().toDouble()) / 100
                - cantVale;
        ui->lineEditTotal->setText(QString::number(total));
    }
}

totalizar::~totalizar()
{
    delete ui;
    delete base;
}

void totalizar::on_pushButtonTicket_clicked()
{
    ticket = true;
    factura = false;
    emit accept();
}

void totalizar::on_lineEditDescuento_textChanged(const QString &arg1)
{
    double dto = qBound(0.0, arg1.toDouble(), 100.0);
    double importeBase = ui->lineEditImporte->text().toDouble();
    total = std::round(importeBase * (100.0 - dto)) / 100.0;
    if (ui->checkBoxVale->isChecked()) {
        total = std::round((total - cantVale) * 100.0) / 100.0;
        if (importeBase >= 0.0 && total < 0.0) {
            total = 0.0;
        }
        valeUsado = true;
    }
    ui->lineEditTotal->setText(QString::number(total, 'f', 2));
    descuento = dto;
    emit on_lineEditEntrega_textChanged(ui->lineEditEntrega->text());
}

void totalizar::on_lineEditEntrega_textChanged(const QString &arg1)
{
    if (arg1.trimmed().isEmpty()) {
        entrega = 0.0;
        cambio = 0.0;
        ui->lineEditCambio->clear();
        return;
    }
    double ent = arg1.toDouble();
    double vuelta = std::round((ent - ui->lineEditTotal->text().toDouble()) * 100.0) / 100.0;
    ui->lineEditCambio->setText(QString::number(vuelta, 'f', 2));
    entrega = ent;
    cambio = vuelta;
}

void totalizar::on_comboBox_currentTextChanged(const QString &arg1)
{
    efectivo = arg1;
    qDebug() << efectivo;
}

void totalizar::on_comboBox_currentIndexChanged(int index)
{
    if (index >= 0) {
        efectivo = ui->comboBox->currentText();
        formaPago = ui->comboBox->currentData().toInt();
    }
    qDebug() << "Forma pago seleccionada:" << efectivo << "ID:" << formaPago;
}

void totalizar::keyPressEvent(QKeyEvent *e)
{
    switch (e->key()) {
    case Qt::Key_F1:
        facturacion = "0";
        qDebug() << "F1 pulsada";
        this->setStyleSheet("background-color:#DEDEDE;");
        break;
    case Qt::Key_F2:
        if (ui->comboBox->currentText() == "Visa") {
            break;
        }
        facturacion = "1";
        qDebug() << "F2 pulsada";
        emit on_pushButtonCobrar_clicked();
        break;
    case Qt::Key_F8:
        emit on_pushButtonCobrar_clicked();
        break;
    case Qt::Key_F9:
        emit on_pushButtonTicket_clicked();
        break;
    case Qt::Key_F10:
        // F10: Activar el checkbox de "no regalo" y cobrar con ticket
        ui->checkBoxNoTicketRegalo->setChecked(true);
        emit on_pushButtonTicket_clicked();
        break;
    default:
        qDebug() << "Otra tecla pulsada";
        break;
    }
}

void totalizar::on_pushButtonCobrar_clicked()
{
    ticket = false;
    factura = false;
    emit accept();
}

void totalizar::on_pushButtonFactura_clicked()
{
    ticket = true;
    factura = true;
    emit accept();
}

void totalizar::on_checkBoxVale_stateChanged(int arg1)
{
    double importeBase = ui->lineEditImporte->text().toDouble();
    double dto = qBound(0.0, ui->lineEditDescuento->text().toDouble(), 100.0);
    total = std::round(importeBase * (100.0 - dto)) / 100.0;
    if (arg1 > 0) {
        total = std::round((total - cantVale) * 100.0) / 100.0;
        if (importeBase >= 0.0 && total < 0.0) {
            total = 0.0;
        }
        valeUsado = true;
    } else {
        valeUsado = false;
    }
    ui->lineEditTotal->setText(QString::number(total, 'f', 2));
    emit on_lineEditEntrega_textChanged(ui->lineEditEntrega->text());
    qDebug() << arg1;
}

void totalizar::on_checkBoxNoTicketRegalo_stateChanged(int arg1)
{
    // Actualizar el flag segun el estado del checkbox
    noTicketRegalo = (arg1 == Qt::Checked);
}
