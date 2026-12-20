#include "aceptarpedido.h"
#include <QInputDialog>
#include <QMessageBox>
#include <QStandardItemModel>
#include "ui_aceptarpedido.h"
#include "syncmanager.h"

AceptarPedido::AceptarPedido(
    QString pedido, QString proveedor, QString nDoc, QString fechaPedido, QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::AceptarPedido)
{
    ui->setupUi(this);
    correcto = false;
    idPedido = pedido;
    ui->labelProveedor->setText(proveedor);
    descuento = 1;
    idProveedor = base.idProveedor(proveedor, conf->getConexionLocal());
    descuentoReal = 0;
    fecha = fechaPedido;
    this->nDoc = nDoc;
    ui->lineEditNDoc->setText(nDoc);
    ui->dateEditDocumento->setDate(QDate::fromString(fecha, "yyyy-MM-dd"));
    modeloPedido = new QSqlQueryModel(this);
    QSqlQuery qPedido(QSqlDatabase::database(conf->getConexionLocal()));
    qPedido.prepare("SELECT * FROM lineaspedido_tmp WHERE idPedido = ?");
    qPedido.bindValue(0, idPedido);
    qPedido.exec();
    modeloPedido->setQuery(qPedido);
    llenarTabla(idPedido, descuento);
}

AceptarPedido::~AceptarPedido()
{
    delete ui;
}

void AceptarPedido::llenarTabla(QString idPedido, double desc)
{
    double totalBase = 0, totalIva = 0, totalRe = 0, totalGeneral = 0;

    // Consulta para agrupar por tipo de IVA
    QSqlQuery query(QSqlDatabase::database(conf->getConexionLocal()));
    query.prepare("SELECT tipoIva, "
                  "SUM(totalbase) AS totalBase, "
                  "SUM(iva) AS totalIva, "
                  "SUM(re) AS totalRe, "
                  "(SUM(totalbase) + SUM(iva) + SUM(re)) AS totalGeneral "
                  "FROM lineaspedido_tmp "
                  "WHERE idPedido = ? "
                  "GROUP BY tipoIva");
    query.bindValue(0, idPedido);
    if (!query.exec()) {
        QMessageBox::critical(this, "Error", "Error al consultar los datos agrupados por IVA");
        return;
    }

    QAbstractItemModel *modeloAnterior = ui->tableView->model();
    // Crear un modelo de tabla para mostrar los datos agrupados
    QStandardItemModel *modelo = new QStandardItemModel(this);

    // Definir encabezados
    modelo->setHorizontalHeaderLabels(QStringList() << "Tipo IVA" << "Base Imponible"
                                                    << "Total IVA" << "Total RE"
                                                    << "Total General");

    // Procesar resultados de la consulta
    while (query.next()) {
        QList<QStandardItem *> fila;

        // Obtener valores
        double tipoIva = query.value("tipoIva").toDouble();
        double base = query.value("totalBase").toDouble();
        double iva = query.value("totalIva").toDouble();
        double re = query.value("totalRe").toDouble();
        double total = query.value("totalGeneral").toDouble();

        // Crear celdas de la fila
        fila << new QStandardItem(QString::number(tipoIva))               // Tipo IVA
             << new QStandardItem(QString::number(base * desc, 'f', 2))   // Base Imponible
             << new QStandardItem(QString::number(iva * desc, 'f', 2))    // IVA
             << new QStandardItem(QString::number(re * desc, 'f', 2))     // Recargo de Equivalencia
             << new QStandardItem(QString::number(total * desc, 'f', 2)); // Total General

        // Agregar fila al modelo
        modelo->appendRow(fila);

        // Sumar totales generales
        totalBase += base;
        totalIva += iva;
        totalRe += re;
        totalGeneral += total;
    }

    // Establecer el modelo en la vista de tabla
    ui->tableView->setModel(modelo);
    if (modeloAnterior && modeloAnterior != modelo) {
        modeloAnterior->deleteLater();
    }
    ui->tableView->resizeColumnsToContents();

    //Mostrar los totales generales en los campos correspondientes
    ui->leTotalBase->setText(QString::number(totalBase * desc, 'f', 2));
    ui->leTotalIva->setText(QString::number(totalIva * desc, 'f', 2));
    ui->leTotalRe->setText(QString::number(totalRe * desc, 'f', 2));
    ui->leTotal->setText(QString::number(totalGeneral * desc, 'f', 2));
    //ui->leLineas->setText(QString::number(modeloPedido->rowCount()));
}

bool AceptarPedido::procesarPedido(QSqlQueryModel *modelo)
{
    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    db.transaction();

    QStringList datos;
    QString idLinea, ean, descripcion, lote, fechaCaducidad, descuentoLinea, tipoIva, baseProducto,
        baseLinea, ivaLinea, reLinea;
    int uds = 0, unidades = 0, bonificacion = 0, tipoActualizacion = 0; //0-preguntar 1-pedido 2 almacen
    double precioCosto, pvp;
    if (ui->comboBox->currentText() == "Seleccionar") {
        QMessageBox msg;
        msg.setText("Seleccione primero");
        msg.setInformativeText(
            "Antes de poder aceptar el pedido debe indicar si es un albarán o una factura");
        msg.exec();
        db.rollback();
        return false;
    }
    if (ui->lineEditNDoc->text().isEmpty()) {
        QMessageBox msg;
        msg.setText("Falta el número de documento");
        msg.setInformativeText("Antes de poder aceptar el pedido debe indicar el número del "
                               "documento al que pertenece");
        msg.exec();
        db.rollback();
        return false;
    }

    // Asegurar que la fecha del documento esté correctamente asignada desde el UI (formato yyyy-MM-dd)
    if (ui->dateEditDocumento->date().isValid()) {
        fecha = ui->dateEditDocumento->date().toString("yyyy-MM-dd");
    } else if (fecha.isEmpty()) {
        fecha = QDate::currentDate().toString("yyyy-MM-dd");
    }

    // Recuperar las notas del pedido temporal antes de que sea eliminado
    QString notasPedido = "";
    QSqlQuery queryNotes(QSqlDatabase::database(conf->getConexionLocal()));
    queryNotes.prepare("SELECT notas FROM albaranes_tmp WHERE id = :id");
    queryNotes.bindValue(":id", idPedido);
    if (queryNotes.exec() && queryNotes.next()) {
        notasPedido = queryNotes.value("notas").toString();
    }

    // Cargar todas las filas del modelo (QSqlQueryModel solo precarga 256 por defecto)
    while (modelo->canFetchMore()) {
        modelo->fetchMore();
    }

    int totalUnidades = 0;
    for (int i = 0; i < modelo->rowCount(); ++i) {
        datos.clear();
        idLinea = modelo->record(i).value("id").toString();
        ean = modelo->record(i).value("cod").toString();
        unidades = modelo->record(i).value("cantidad").toInt();
        bonificacion = modelo->record(i).value("bonificacion").toInt();
        uds = unidades + bonificacion;
        totalUnidades += uds;
        descuentoLinea = modelo->record(i).value("descuento1").toString();
        descripcion = modelo->record(i).value("descripcion").toString();
        lote = modelo->record(i).value("lote").toString();
        
        // Sanitizar fechaCaducidad (leer QDate directamente para compatibilidad Qt 6 + MariaDB)
        QVariant fcVar = modelo->record(i).value("fc");
        QDate dCad = fcVar.toDate();
        if (!dCad.isValid()) {
            dCad = QDate::fromString(fcVar.toString().left(10), "yyyy-MM-dd");
        }
        fechaCaducidad = dCad.isValid()
                             ? dCad.toString("yyyy-MM-dd")
                             : QDate::currentDate().toString("yyyy-MM-dd");
        precioCosto = modelo->record(i).value("costo").toDouble();
        pvp = modelo->record(i).value("pvp").toDouble();
        baseProducto = modelo->record(i).value("base").toString();
        tipoIva = modelo->record(i).value("tipoIva").toString();
        baseLinea = modelo->record(i).value("totalbase").toString();
        ivaLinea = modelo->record(i).value("iva").toString();
        reLinea = modelo->record(i).value("re").toString();
        //qDebug() << ean << " " << descripcion << " " << uds << " " << lote << " " << fechaCaducidad << " " << precioCosto << " " <<pvp;

        // Verificar existencia del artículo ANTES de modificar lotes o stock
        QSqlRecord registroProd = base.consulta_producto(conf->getConexionLocal(), ean);
        if (registroProd.isEmpty()) continue;

        // Gestión de lotes y stock
        int udsPorProcesar = uds;

        // 1. Si las unidades a procesar son POSITIVAS, compensar cualquier lote negativo previo (tanto "2000-01-01" como otras fechas)
        if (udsPorProcesar > 0) {
            udsPorProcesar = base.compensarStockNegativo(conf->getConexionLocal(), ean, udsPorProcesar);
        }

        // 2. Procesar las unidades restantes (tanto positivas como negativas) en el lote real del pedido
        if (udsPorProcesar != 0) {
            if (udsPorProcesar < 0) {
                QMessageBox warnNeg(this);
                warnNeg.setIcon(QMessageBox::Warning);
                warnNeg.setWindowTitle(tr("Confirmar línea negativa en pedido"));
                warnNeg.setText(tr("La línea del producto '%1' (%2) tiene una cantidad negativa (%3 uds).")
                                    .arg(descripcion, ean)
                                    .arg(udsPorProcesar));
                warnNeg.setInformativeText(tr("Fecha de caducidad indicada: %1\nLote: %2\n\n"
                                              "¿Desea CONFIRMAR el descuento de stock o RECHAZAR la operación?")
                                               .arg(fechaCaducidad, lote.isEmpty() ? tr("(sin lote)") : lote));
                QPushButton *btnConfirmar = warnNeg.addButton(tr("Confirmar operación"), QMessageBox::AcceptRole);
                QPushButton *btnRechazar = warnNeg.addButton(tr("Rechazar"), QMessageBox::RejectRole);
                warnNeg.setDefaultButton(btnRechazar);
                warnNeg.exec();
                if (warnNeg.clickedButton() != btnConfirmar) {
                    db.rollback();
                    return false;
                }
            }

            QString idLoteReal = base.idLote(conf->getConexionLocal(), ean, lote, fechaCaducidad);
            bool descontadoPorDisminuir = false;

            if (idLoteReal == "0" && udsPorProcesar < 0) {
                QSqlDatabase dbLocal = QSqlDatabase::database(conf->getConexionLocal());
                auto hayStockPositivoEnFecha = [&](const QString &f) -> bool {
                    QSqlQuery qCheck(dbLocal);
                    qCheck.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM lotes WHERE ean = ? AND fecha = ? AND cantidad > 0");
                    qCheck.bindValue(0, ean);
                    qCheck.bindValue(1, f);
                    return (qCheck.exec() && qCheck.next() && qCheck.value(0).toDouble() > 0.0);
                };

                // Si la fecha indicada tiene stock positivo bajo otro código de lote,
                // descontar directamente por fecha sin crear un lote negativo paralelo.
                if (hayStockPositivoEnFecha(fechaCaducidad)) {
                    base.disminuirLote(ean, fechaCaducidad, -udsPorProcesar);
                    descontadoPorDisminuir = true;
                } else {
                    // Al descontar unidades, si la fecha no coincide con ninguna fecha existente en el almacén, consultar al usuario
                    QSqlQuery qFechas(dbLocal);
                    qFechas.prepare("SELECT DATE_FORMAT(fecha, '%Y-%m-%d') AS f, sum(cantidad) AS cant "
                                    "FROM lotes WHERE ean = ? GROUP BY fecha HAVING cant > 0 ORDER BY f ASC");
                    qFechas.bindValue(0, ean);
                    QStringList opcionesFechas;
                    if (qFechas.exec()) {
                        while (qFechas.next()) {
                            opcionesFechas << QString("%1 (Stock: %2)").arg(qFechas.value("f").toString()).arg(qFechas.value("cant").toString());
                        }
                    }
                    if (!opcionesFechas.isEmpty()) {
                        bool ok = false;
                        QString promptText = QString("La fecha '%1' para descontar el producto '%2' no coincide con ninguna fecha registrada.\n"
                                                     "Seleccione de qué fecha desea descontar:").arg(fechaCaducidad).arg(descripcion);
                        QString seleccion = QInputDialog::getItem(
                            this,
                            "Seleccionar fecha a descontar",
                            promptText,
                            opcionesFechas, 0, false, &ok);
                        if (ok && !seleccion.isEmpty()) {
                            fechaCaducidad = seleccion.split(" ").first();
                            idLoteReal = base.idLote(conf->getConexionLocal(), ean, lote, fechaCaducidad);
                        }
                    }
                    // Si tras elegir fecha no coincide exactamente el campo 'lote', descontar igualmente sobre el stock positivo de esa fecha
                    if (idLoteReal == "0" && hayStockPositivoEnFecha(fechaCaducidad)) {
                        base.disminuirLote(ean, fechaCaducidad, -udsPorProcesar);
                        descontadoPorDisminuir = true;
                    }
                }
            }

            if (!descontadoPorDisminuir) {
                if (idLoteReal == "0") {
                    base.crearLote(conf->getConexionLocal(),
                                   ean,
                                   lote,
                                   fechaCaducidad,
                                   QString::number(udsPorProcesar));
                    qDebug() << "Creando lote real: " << lote << " - Uds: " << udsPorProcesar;
                } else {
                    base.aumentarLote(conf->getConexionLocal(), idLoteReal, udsPorProcesar);
                    qDebug() << "Actualizando lote real: " << idLoteReal << " - Uds: " << udsPorProcesar;
                }
            }
        }

        //Comprobar cambio de nombre o PVP y actualizar artículos
        QString descripcionAnterior = registroProd.value("descripcion").toString();
        QString precioAnterior = registroProd.value("pvp").toString();
        switch (tipoActualizacion) {
        case 2:
            descripcion = descripcionAnterior;
            pvp = precioAnterior.toDouble();
            break;
        case 0:
            if (!(descripcionAnterior == descripcion && precioAnterior == QString::number(pvp))) {
                CambioDatosProducto cdDlg(descripcion,
                                          descripcionAnterior,
                                          QString::number(pvp),
                                          precioAnterior,
                                          this);
                cdDlg.exec();
                descripcion = cdDlg.nombre;
                pvp = cdDlg.pvp.toDouble();
                tipoActualizacion = cdDlg.tipoActualizacion;
                if (precioAnterior != QString::number(pvp)) {
                    base.insertarEtiqueta(conf->getConexionLocal(), ean);
                }
            }
            break;

        case 1:
            if (precioAnterior != QString::number(pvp)) {
                base.insertarEtiqueta(conf->getConexionLocal(), ean);
            }
        default:
            break;
        }

        datos.append(ean);
        datos.append(descripcion);
        datos.append(QString::number(pvp));
        datos.append(tipoIva);
        datos.append(QString::number(precioCosto));
        datos.append(fecha);
        if (base.actualizarArticulosDesdeCompras(conf->getConexionLocal(), datos)) {
            qDebug() << "actualizando " << datos.at(1);
        } else {
            QMessageBox msg(this);
            msg.setText("ERROR");
            msg.setInformativeText(
                "No se ha podido actualizar la información de la tabla artículos");
            msg.exec();
            db.rollback();
            return false;
        }

        //Grabar linea pedido
        QStringList datosLineaPedido;
        datosLineaPedido.clear();
        datosLineaPedido.append(nDoc);
        datosLineaPedido.append(idProveedor);
        datosLineaPedido.append(ean);
        datosLineaPedido.append(descripcion);
        datosLineaPedido.append(QString::number(unidades));
        datosLineaPedido.append(QString::number(bonificacion));
        datosLineaPedido.append(lote);
        datosLineaPedido.append(fechaCaducidad);
        datosLineaPedido.append(QString::number(precioCosto));
        datosLineaPedido.append(descuentoLinea);
        datosLineaPedido.append(baseProducto);
        datosLineaPedido.append(tipoIva);
        datosLineaPedido.append(baseLinea);
        datosLineaPedido.append(ivaLinea);
        datosLineaPedido.append(reLinea);
        datosLineaPedido.append(QString::number(pvp));
        if (!base.pasarLineaPedidoAHistorico(conf->getConexionLocal(), datosLineaPedido)) {
            db.rollback();
            return false;
        }
    }
    //Grabar pedido
    QStringList datosPedido;
    datosPedido.clear();
    datosPedido.append(idProveedor);
    datosPedido.append(nDoc);
    datosPedido.append(fecha);
    datosPedido.append(QString::number(modeloPedido->rowCount()));
    datosPedido.append(QString::number(totalUnidades));
    datosPedido.append(QString::number(descuentoReal));

    datosPedido.append(ui->leTotalBase->text());
    datosPedido.append(ui->leTotalIva->text());
    datosPedido.append(ui->leTotalRe->text());
    datosPedido.append(ui->leTotal->text());
    if (ui->comboBox->currentText() == "Factura") {
        datosPedido.append(ui->lineEditNDoc->text());
    } else {
        datosPedido.append("0");
    }
    // Añadir el campo de notas recuperado
    datosPedido.append(notasPedido);

    if (!base.contabilizarPedido(conf->getConexionLocal(), datosPedido)) {
        db.rollback();
        return false;
    }
    qDebug() << "Pedido grabado";
    QStringList datosFactura;
    datosFactura.clear();
    datosFactura.append(ui->lineEditNDoc->text());
    datosFactura.append(fecha);
    datosFactura.append(base.idProveedor(ui->labelProveedor->text(), conf->getConexionLocal()));
    datosFactura.append(ui->leTotalBase->text());
    datosFactura.append(ui->leTotalIva->text());
    datosFactura.append(ui->leTotalRe->text());
    datosFactura.append(ui->leTotal->text());

    if (ui->comboBox->currentText() == "Factura") {
        datosFactura.append(ui->dateEditVencimiento->date().toString("yyyy-MM-dd"));
        datosFactura.append("0");
        datosFactura.append(notasPedido); // Guardar notas en factura
        if (!base.grabarFactura(conf->getConexionLocal(), datosFactura)) {
            db.rollback();
            base.insertarLog(conf->getConexionLocal(),
                             "Error",
                             conf->getUsuario(),
                             "Error al grabar la factura: " + datosFactura.at(0));
            return false;
        }
    } else {
        datosFactura.append("0");
        datosFactura.append("0");
        datosFactura.append(notasPedido); // Guardar notas en albarán
        if (!base.grabarAlbaran(conf->getConexionLocal(), datosFactura)) {
            db.rollback();
            base.insertarLog(conf->getConexionLocal(),
                             "Error",
                             conf->getUsuario(),
                             "Error al grabar el albarán: " + datosFactura.at(0));
            return false;
        }
    }
    qDebug() << "Factura grabada";
    base.insertarLog(conf->getConexionLocal(),
                     "Info",
                     conf->getUsuario(),
                     "Registrada la factura o albarán" + datosFactura.at(0));

    // Borrar el pedido temporal (albaranes_tmp y lineaspedido_tmp) tras haber procesado todo con éxito
    base.borrarPedido(conf->getConexionLocal(), idPedido);

    db.commit();

    // Disparar sincronización inmediata con la nube para que los lotes y el stock se reflejen al instante
    if (SyncManager::instance()) {
        SyncManager::instance()->sincronizar();
    }

    return true;
}

void AceptarPedido::on_doubleSpinBox_valueChanged(double arg1)
{
    descuento = ((100 - arg1) / 100);
    descuentoReal = arg1;
    llenarTabla(idPedido, descuento);
}

void AceptarPedido::on_pushButton_clicked()
{
    correcto = procesarPedido(modeloPedido);
    if (correcto) {
        qDebug() << "Pedido aceptado";
        close();
    }
}

void AceptarPedido::on_lineEditNDoc_textChanged(const QString &arg1)
{
    nDoc = arg1;
}

void AceptarPedido::on_comboBox_currentTextChanged(const QString &arg1)
{
    if (arg1 == "Factura") {
        ui->dateEditVencimiento->setEnabled(true);
        ui->dateEditVencimiento->setDate(QDate::currentDate());
    } else {
        ui->dateEditVencimiento->setEnabled(false);
    }
}
