#include "tpv.h"
#include "verifactuclass.h"
#include <QApplication>
#include <QDate>
#include <QDebug>
#include <QDir>
#include <QItemDelegate>
#include <QString>
#include <QThreadPool>
#include <QtConcurrent>
#include <QCryptographicHash>
#include "dialogfecha.h"
#include "imprimirfactura.h"
#include "imprimirticket.h"
#include "ui_tpv.h"
#include <QCursor>
#include "visorimagenes.h"
#include "buscarcliente.h"
#include "buscarpornotas.h"
#include "encargosdialog.h"
#include "gestorencargosdialog.h"
#include <QTextDocument>
#include <QPrinter>
#include <QProcess>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QSqlRecord>
#include <QUuid>

Tpv::Tpv(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::Tpv)
{
    buscar = nullptr;
    totalizacion = nullptr;
    clien = nullptr;
    visor = nullptr;
    idVale = 0;
    idEncargoPendiente = 0;
    cliente = 0;
    descuentoCliente = 0;
    vale = 0;
    ui->setupUi(this);
    setAttribute(Qt::WA_DeleteOnClose);
    ui->labelFoto->setCursor(Qt::PointingHandCursor);
    connect(ui->labelFoto, SIGNAL(clicked()), this, SLOT(mostrarFoto()));
    ticketActual = ticketActualizado();
    ticket = base.obtenerNumeroUltimoTicket(QSqlDatabase::database(conf->getConexionLocal())) + 1;
    llenar_usuarios(QSqlDatabase::database(conf->getConexionLocal()));

    modeloTicket = new QSqlTableModel(this, QSqlDatabase::database(conf->getConexionLocal()));
    cambiarTicket(ticketActual);

    modeloTicketPendiente = new QStandardItemModel(this);
    recuperarTicketsPendientes();
    ui->tableViewTicketsPendientes->hideColumn(0);
    ui->lineEdit_cod_cliente->setText("1");
    on_lineEdit_cod_cliente_editingFinished();
    permisos();
}

void Tpv::permisos() {
    if (!conf) return;
    int rol = conf->getRol();
    if (rol < 0) return;

    // Mapa de permisos granulares para el TPV
    QMap<QString, QWidget*> mapa = {
        {"tpv.anadir", ui->btn_anadir},
        {"tpv.borrar", ui->btn_borrar},
        {"tpv.borrar_todo", ui->pushButtonBorrarTodo},
        {"tpv.cobrar", ui->btn_cobrar},
        {"tpv.preticket", ui->btn_preTicket},
        {"tpv.hacer_encargo", ui->btn_encargo},
        {"tpv.gestor_encargos", ui->btnGestorEncargos}
    };

    for (auto it = mapa.begin(); it != mapa.end(); ++it) {
        if (it.value()) {
            it.value()->setEnabled(conf->permisos()->tiene(it.key()));
        }
    }
}

Tpv::~Tpv()
{
    delete ui;
    //db.removeDatabase("DB");
}

void Tpv::on_btn_cerrar_clicked()
{
    this->close();
}

void Tpv::closeEvent(QCloseEvent *event)
{
    emit cerrar_tpv();
    event->accept();
}

bool Tpv::llenar_usuarios(QSqlDatabase db)
{
    //Llenar el combo con los usuarios disponibles

    consulta = base.usuarios(db);
    if (consulta.isActive()) {
        while (consulta.next()) {
            QString id = consulta.value(0).toString();
            QString nombre = consulta.value(1).toString();
            // Guardamos el ID como Data para poder buscarlo fácilmente por código
            ui->comboBox_vendedor->addItem(id + "-" + nombre, id);
            ui->comboBox_vendedor->update();
        }
        consulta.first();
        usuario = consulta.value(0).toInt();
        return true;
    }

    return false;
}

double Tpv::calcularPrecioTotal()
{
    double total = 0.0;
    if (modeloTicket->rowCount() == 0) {
        ui->lcdNumber_total->display(total);
    }
    for (int i = 0; i < modeloTicket->rowCount(); ++i) {
        total += modeloTicket->record(i).value(8).toDouble();
    }
    ui->lcdNumber_total->display(total);
    return total;
}

double Tpv::redondear(double num, int dec)
{
    if (qFuzzyIsNull(num))
        return 0.0;
    const double factor = std::pow(10.0, qMax(0, dec));
    return std::round(num * factor) / factor;
}

void Tpv::calcularNumProductos()
{
    int total = 0;
    for (int i = 0; i < modeloTicket->rowCount(); ++i) {
        QModelIndex indice = modeloTicket->index(i, 4);
        total += modeloTicket->data(indice).toInt();
    }
    ui->lcdProductos->display(total);
}

bool Tpv::actualizarLineaTicket(QList<QString> lista)
{
    QSqlQuery query(QSqlDatabase::database(conf->getConexionLocal()));
    query.prepare("INSERT INTO lineasticket_tmp VALUES (NULL,?,?,?,?,?,?,?,?)");
    //query.prepare("INSERT INTO lineasticket_tmp (orden, cod, descripcion, cantidad, precio, descuento, totallinea) VALUES (?,?,?,?,?,?,?)");
    query.bindValue(0, ticketActual);
    // Recortar al límite real de las columnas `cod` (VARCHAR(13)) y `descripcion` (CHAR(50))
    // para evitar rechazos silenciosos en MariaDB con títulos largos (p. ej. gastos de envío web).
    query.bindValue(1, lista.at(0).trimmed().left(13));
    query.bindValue(2, lista.at(1).trimmed().left(50));
    query.bindValue(3, lista.at(2).toInt());
    query.bindValue(4, lista.at(3).toInt());
    query.bindValue(5, lista.at(4).toDouble());
    query.bindValue(6, lista.at(5).toDouble());
    query.bindValue(7, lista.at(6).toDouble());
    if (!query.exec()) {
        qDebug() << query.lastError().text();
        return false;
    }

    return true;
}

void Tpv::recuperarTicketsPendientes()
{
    modeloTicketPendiente->clear();
    //2025-10-11
    QSqlQuery listaTicketsPendientes = base.tcketsPendientes(
        QSqlDatabase::database(conf->getConexionLocal()));
    int row = 0;
    while (listaTicketsPendientes.next()) {
        QStandardItem *itemOrden = new QStandardItem(listaTicketsPendientes.value(0).toString());
        modeloTicketPendiente->setItem(row, 0, itemOrden);
        QStandardItem *itemCliente = new QStandardItem(
            base.nombreCliente(listaTicketsPendientes.value(1).toString()));
        modeloTicketPendiente->setItem(row, 1, itemCliente);
        QStandardItem *itemVendedor = new QStandardItem(
            base.nombreUsusario(listaTicketsPendientes.value(2).toString(),
                                conf->getConexionLocal()));
        modeloTicketPendiente->setItem(row, 2, itemVendedor);
        QStandardItem *itemCodCliente = new QStandardItem(
            listaTicketsPendientes.value(1).toString());
        modeloTicketPendiente->setItem(row, 3, itemCodCliente);
        QStandardItem *itemCodVendedor = new QStandardItem(
            listaTicketsPendientes.value(2).toString());
        modeloTicketPendiente->setItem(row, 4, itemCodVendedor);
        row++;
    }

    ui->tableViewTicketsPendientes->setModel(modeloTicketPendiente);
    ui->tableViewTicketsPendientes->hideColumn(0);
    ui->tableViewTicketsPendientes->hideColumn(3);
    ui->tableViewTicketsPendientes->hideColumn(4);
}

void Tpv::actualizarParrillaVentas()
{
    cambiarTicket(ticketActual);
}

void Tpv::cambiarTicket(int i)
{
    ticketActual = i;
    modeloTicket->setTable("lineasticket_tmp");
    modeloTicket->setFilter("orden = " + QString::number(ticketActual));
    modeloTicket->select();

    ui->tableView->setModel(modeloTicket);
    ui->tableView->hideColumn(0);
    ui->tableView->hideColumn(1);
    ui->tableView->resizeColumnsToContents();

    if (m_pedidosWebPorTicketTmp.contains(ticketActual)) {
        setWindowTitle(
            tr("TPV — Pedido Web #%1")
                .arg(m_pedidosWebPorTicketTmp.value(ticketActual).wcOrderNumber));
    } else {
        setWindowTitle(tr("TPV"));
    }

    calcularPrecioTotal();
    calcularNumProductos();
}

void Tpv::ticketNuevo(int ticketnuevo)
{
    ticketActual = ticketnuevo;
    cliente = ui->lineEdit_cod_cliente->text().toInt();
    usuario = ui->comboBox_vendedor->currentData().toString().isEmpty()
                  ? ui->comboBox_vendedor->currentText().section('-', 0, 0).toInt()
                  : ui->comboBox_vendedor->currentData().toInt();
    base.nuevoTicketTmp(ticketActual, cliente, usuario);
    recuperarTicketsPendientes();
    actualizarParrillaVentas();
}

int Tpv::ticketActualizado()
{
    ticketActual = base.maxTicketPendiente(QSqlDatabase::database(conf->getConexionLocal()));
    return ticketActual;
}

QStringList Tpv::recopilarDatosTicket()
{
    QStringList datosTicket;
    datosTicket.clear();
    datosTicket.append(QString::number(ticket));
    QString idVendedor = ui->comboBox_vendedor->currentData().toString();
    if (idVendedor.isEmpty()) {
        idVendedor = ui->comboBox_vendedor->currentText().section('-', 0, 0).trimmed();
    }
    datosTicket.append(idVendedor);
    datosTicket.append(ui->lineEdit_cod_cliente->text());
    datosTicket.append(QDate::currentDate().toString("yyyy-MM-dd"));
    datosTicket.append(QTime::currentTime().toString());
    datosTicket.append(recopilarBasesIvas());

    return datosTicket;
}

QStringList Tpv::recopilarBasesIvas()
{
    QStringList basesIvas;
    // Calcular a partir de los tramos ya redondeados al céntimo para garantizar
    // que CuotaTotal == sum(CuotaRepercutida) en el XML de Veri*Factu.
    const QList<verifactuClass::DesgloseIva> desgloses = recopilarDesglosesIva();
    double TotalBase = 0.0;
    double TotalIva = 0.0;
    for (const verifactuClass::DesgloseIva &tramo : desgloses) {
        TotalBase += tramo.baseImponible;
        TotalIva += tramo.cuota;
    }
    basesIvas.append(QString::number(TotalBase, 'f', 2));
    basesIvas.append(QString::number(TotalIva, 'f', 2));

    return basesIvas;
}

QList<verifactuClass::DesgloseIva> Tpv::recopilarDesglosesIva()
{
    // Agrupar totales brutos (IVA incluido) por tipo impositivo real (ej: 4%, 10%, 21%, 0%)
    QMap<double, double> totalBrutoPorTramo;
    double sumaBrutaLineas = 0.0;
    for (int i = 0; i < modeloTicket->rowCount(); ++i) {
        sumaBrutaLineas += modeloTicket->record(i).value(8).toDouble();
    }
    double factorDescuento = 1.0;
    if (totalizacion) {
        if (qAbs(sumaBrutaLineas) > 0.0001) {
            factorDescuento = totalizacion->total / sumaBrutaLineas;
        } else if (totalizacion->descuento > 0.0) {
            factorDescuento = (100.0 - totalizacion->descuento) / 100.0;
        }
    }

    for (int i = 0; i < modeloTicket->rowCount(); ++i) {
        const double tipoIva = modeloTicket->record(i).value(5).toDouble();
        const double totalLinea = modeloTicket->record(i).value(8).toDouble() * factorDescuento;
        totalBrutoPorTramo[tipoIva] += totalLinea;
    }

    // Redondear cada tramo por separado al céntimo y ajustar residuo en el mayor tramo
    QMap<double, double> totalesTramoRedondeados;
    double sumaTramos = 0.0;
    double tipoMayorImporte = 0.0;
    double maxImporteAbs = -1.0;
    for (auto it = totalBrutoPorTramo.constBegin(); it != totalBrutoPorTramo.constEnd(); ++it) {
        const double totalTramo = std::round(it.value() * 100.0) / 100.0;
        totalesTramoRedondeados.insert(it.key(), totalTramo);
        sumaTramos += totalTramo;
        if (qAbs(totalTramo) > maxImporteAbs) {
            maxImporteAbs = qAbs(totalTramo);
            tipoMayorImporte = it.key();
        }
    }

    if (totalizacion && !totalesTramoRedondeados.isEmpty()) {
        const double residuo = std::round((totalizacion->total - sumaTramos) * 100.0) / 100.0;
        if (qAbs(residuo) >= 0.005 && qAbs(residuo) <= 0.05) {
            totalesTramoRedondeados[tipoMayorImporte] =
                std::round((totalesTramoRedondeados[tipoMayorImporte] + residuo) * 100.0) / 100.0;
        }
    }

    QList<verifactuClass::DesgloseIva> lista;
    for (auto it = totalesTramoRedondeados.constBegin(); it != totalesTramoRedondeados.constEnd(); ++it) {
        const double tipoIva = it.key();
        const double totalTramo = it.value();
        const double baseRedondeada = std::round((totalTramo / (1.0 + (tipoIva / 100.0))) * 100.0) / 100.0;
        const double cuotaRedondeada = std::round((totalTramo - baseRedondeada) * 100.0) / 100.0;

        verifactuClass::DesgloseIva d;
        d.tipoImpositivo = tipoIva;
        d.baseImponible = baseRedondeada;
        d.cuota = cuotaRedondeada;
        lista.append(d);
    }
    return lista;
}

QString Tpv::formatearCadena(QString cadena, int tamano)
{
    if (cadena.length() >= tamano) {
        cadena.resize(tamano);
        return cadena;
    }
    int diferencia = tamano - cadena.length();
    for (int i = 0; i < diferencia; ++i) {
        cadena += " ";
    }
    return cadena;
}

void Tpv::datosProducto(QString IdProducto)
{
    const bool esPack =
        MotorPromociones::esArticuloPack(conf->getConexionLocal(), IdProducto);
    QList<MotorPromociones::ComponentePack> compsPack;
    if (esPack) {
        compsPack =
            MotorPromociones::obtenerComponentesPack(conf->getConexionLocal(), IdProducto);
    }
    if (esPack && !compsPack.isEmpty()) {
        const int stockPack =
            MotorPromociones::calcularStockDisponiblePack(conf->getConexionLocal(), IdProducto);
        ui->labelStock->setText(QString("%1 (Pack)").arg(stockPack));
    } else {
        ui->labelStock->setText(base.sumarStockArticulo(IdProducto, conf->getConexionLocal()));
    }
    QSqlQuery tmp(QSqlDatabase::database(conf->getConexionLocal()));
    // Buscamos la fecha de caducidad más cercana con stock disponible (cantidad > 0)
    // y descartamos la fecha comodín "2000-01-01" de lotes genéricos.
    // Usamos DATE_FORMAT para asegurar el formato de fecha "yyyy-MM-dd".
    tmp.prepare("SELECT DATE_FORMAT(fecha, '%Y-%m-%d') FROM lotes "
                "WHERE ean = ? AND fecha != '2000-01-01' AND cantidad > 0 "
                "ORDER BY fecha ASC");
    tmp.bindValue(0, IdProducto);
    if (tmp.exec() && tmp.first()) {
        ui->labelFecha->setText(tmp.value(0).toString());
    } else {
        ui->labelFecha->setText("");
    }
    QSqlRecord registro = base.consulta_producto(conf->getConexionLocal(), IdProducto);
    
    currentFotoPath = registro.value("foto").toString();
    QString fichero = base.resolverRutaImagen(currentFotoPath);
    QImage foto(fichero);
    QPixmap imagen = QPixmap::fromImage(foto);
    ui->labelFoto->setPixmap(imagen.scaled(200, 200));

    if (esPack && !compsPack.isEmpty()) {
        QString infoPack = tr("<b>PACK COMPUESTO POR:</b><br>");
        for (const auto &c : std::as_const(compsPack)) {
            infoPack += QString("• %1 x %2 (%3) [Stock: %4]<br>")
                            .arg(QString::number(c.cantidad, 'g', 6),
                                 c.descripcion.toHtmlEscaped(),
                                 c.codComponente.toHtmlEscaped(),
                                 QString::number(c.stockActual, 'g', 6));
        }
        const QString notas = registro.value("notas").toString();
        if (!notas.trimmed().isEmpty()) {
            infoPack += "<hr>" + notas;
        }
        ui->textInfo->setHtml(infoPack);
    } else {
        ui->textInfo->setText(registro.value("notas").toString());
    }
}

void Tpv::aplicarPromocionesTicketActual()
{
    // Evitar recursión y no alterar los precios/descuentos de pedidos web importados
    if (m_recalculandoPromos || ticketActual <= 0
        || m_pedidosWebPorTicketTmp.contains(ticketActual)) {
        return;
    }
    m_recalculandoPromos = true;
    const int idCli = ui->lineEdit_cod_cliente->text().toInt();
    MotorPromociones::recalcularTicket(conf->getConexionLocal(), ticketActual, idCli);
    if (modeloTicket) {
        modeloTicket->select();
        ui->tableView->resizeColumnsToContents();
    }
    calcularPrecioTotal();
    calcularNumProductos();
    m_recalculandoPromos = false;
}

QString Tpv::generarDatosFactura(const QStringList datos, const QString ultimoHash)
{
    QString cadena = datos.join("|") + "|" + ultimoHash;

    return cadena;
}

QString Tpv::generarHashFactura(const QString &datosFactura)
{
    QByteArray hash = QCryptographicHash::hash(datosFactura.toUtf8(), QCryptographicHash::Sha256);
    return QString(hash.toHex());
}

bool Tpv::grabarLineasTicket(const QString serie,
                             const QMap<int, QPair<QString, QString>> &fechasDevolucion,
                             bool descontarStock)
{
    QStringList lineaTicket;
    for (int i = 0; i < modeloTicket->rowCount(); i++) {
        lineaTicket.clear();
        lineaTicket.append(serie);
        for (int x = 2; x < modeloTicket->columnCount(); ++x) {
            lineaTicket.append(modeloTicket->record(i).value(x).toString());
        }
        lineaTicket.append(QDate::currentDate().toString("yyyy-MM-dd"));
        lineaTicket.append(QTime::currentTime().toString("hh:mm"));
        QString dato;
        dato = lineaTicket.at(3);
        dato = formatearCadena(dato, 3);
        qDebug() << dato;
        dato = lineaTicket.at(2);
        dato = formatearCadena(dato, 20);
        qDebug() << dato;
        dato = lineaTicket.at(5);
        dato = formatearCadena(dato, 6);
        dato.clear();
        dato = lineaTicket.at(6);
        dato = formatearCadena(dato, 3);
        dato.clear();
        dato = lineaTicket.at(7);
        dato = formatearCadena(" " + dato, 6);
        dato.clear();
        qDebug() << lineaTicket;
        if (!base.grabarLineaTicket(lineaTicket)) {
            throw std::runtime_error("Error grabando llinea de ticktes:");
            return false;
        }
        const QString codArticulo = lineaTicket.at(1).trimmed();
        const int cantLinea = lineaTicket.at(3).toInt();
        // Códigos ficticios/reservados (0 = envíos/comisiones/anticipos/sin SKU, 9999999999999 = vales)
        // no deben descontar stock ni crear lotes en BD.
        const bool esCodigoFicticio =
            (codArticulo == QLatin1String("0") || codArticulo == QLatin1String("9999999999999"));

        if (!descontarStock || esCodigoFicticio) {
            continue;
        }

        // Helper reutilizable para restaurar stock de devolución en un artículo o componente de pack
        auto devolverStockArticulo = [&](const QString &codTarget, int udsDevueltas) {
            int udsRestantes = base.compensarStockNegativo(conf->getConexionLocal(), codTarget, udsDevueltas);
            if (udsRestantes > 0) {
                QString fecha;
                QString lote;
                if (fechasDevolucion.contains(i) && codTarget == codArticulo) {
                    fecha = fechasDevolucion.value(i).first;
                    lote = fechasDevolucion.value(i).second;
                } else {
                    fecha = QDate::currentDate().addYears(1).toString("yyyy-MM-dd");
                }
                QString idLote = base.idLote(conf->getConexionLocal(), codTarget, lote, fecha);

                // Si no se especificó código de lote y existe ya un lote positivo en esa fecha, reutilizarlo
                if (idLote == "0" && lote.isEmpty()) {
                    QSqlQuery qCheck(QSqlDatabase::database(conf->getConexionLocal()));
                    qCheck.prepare("SELECT id FROM lotes WHERE ean = ? AND fecha = ? AND cantidad > 0 LIMIT 1");
                    qCheck.bindValue(0, codTarget);
                    qCheck.bindValue(1, fecha);
                    if (qCheck.exec() && qCheck.next()) {
                        idLote = qCheck.value(0).toString();
                    }
                }

                if (idLote != "0") {
                    base.aumentarLote(conf->getConexionLocal(), idLote, udsRestantes);
                } else {
                    base.crearLote(conf->getConexionLocal(),
                                   codTarget,
                                   lote,
                                   fecha,
                                   QString::number(udsRestantes));
                }
            }
        };

        const bool esPack =
            MotorPromociones::esArticuloPack(conf->getConexionLocal(), codArticulo);
        const QList<MotorPromociones::ComponentePack> compsPack =
            esPack ? MotorPromociones::obtenerComponentesPack(conf->getConexionLocal(), codArticulo)
                   : QList<MotorPromociones::ComponentePack>();
        const QString hoyStr = QDate::currentDate().toString("yyyy-MM-dd");

        if (esPack && !compsPack.isEmpty()) {
            // Si es un pack compuesto, descontar/devolver el stock de cada uno de sus componentes
            if (cantLinea < 0) {
                for (const auto &comp : compsPack) {
                    const int udsComp = qMax(1, int(std::round(qAbs(cantLinea) * comp.cantidad)));
                    devolverStockArticulo(comp.codComponente, udsComp);
                }
            } else if (cantLinea > 0) {
                for (const auto &comp : compsPack) {
                    const int udsComp = qMax(1, int(std::round(cantLinea * comp.cantidad)));
                    if (!base.descontarArticulo(conf->getConexionLocal(), comp.codComponente, udsComp)) {
                        throw std::runtime_error("Error descontando stock de un componente del pack");
                    }
                    base.actualizarFechaVentaArticulo(conf->getConexionLocal(),
                                                      comp.codComponente,
                                                      hoyStr);
                }
                base.actualizarFechaVentaArticulo(conf->getConexionLocal(),
                                                  codArticulo,
                                                  hoyStr);
            }
            continue;
        }

        if (cantLinea < 0) {
            // Devolución en el ticket: primero compensar cualquier lote negativo existente
            devolverStockArticulo(codArticulo, qAbs(cantLinea));
        } else if (cantLinea > 0) {
            if (!base.descontarArticulo(conf->getConexionLocal(), codArticulo, cantLinea)) {
                throw std::runtime_error("Error descontando stock del artículo");
            }
            base.actualizarFechaVentaArticulo(conf->getConexionLocal(),
                                              codArticulo,
                                              hoyStr);
        }
    }
    return true;
}

void Tpv::mostrarFoto()
{
    if (!currentFotoPath.isEmpty()) {
        // Si hay un diálogo modal activo (p. ej. Totalizar o BuscarCliente),
        // abrir el visor en modo modal para evitar que quede bloqueado.
        if (QApplication::activeModalWidget() != nullptr) {
            VisorImagenes visorModal(currentFotoPath, this);
            visorModal.setWindowState(Qt::WindowMaximized);
            visorModal.exec();
            return;
        }

        visor = new VisorImagenes(currentFotoPath, this);
        visor->setAttribute(Qt::WA_DeleteOnClose);
        visor->showMaximized();
    }
}

void Tpv::on_lineEdit_cod_returnPressed()
{
    const QString codEntrada = ui->lineEdit_cod->text().trimmed();
    if (codEntrada.isEmpty()) {
        return;
    }

    QSqlRecord registro = base.consulta_producto(conf->getConexionCommon(), codEntrada);
    
    if (registro.isEmpty()) {
        // Si no coincide con el código principal, intentar resolverlo mediante códigos auxiliares
        const QString cod = base.codigoDesdeAux(conf->getConexionCommon(), codEntrada);
        if (!cod.isEmpty()) {
            registro = base.consulta_producto(conf->getConexionCommon(), cod);
        }
    }
    
    if (!registro.isEmpty()) {
        QList<QString> linea;
        linea << registro.value("cod").toString();
        datosProducto(registro.value("cod").toString());
        linea << registro.value("descripcion").toString();
        linea << ui->lineEdit_Uds->text();
        linea << registro.value("iva").toString();
        
        if (ui->lineEdit_precio->text().isEmpty()) {
            linea << QString::number(registro.value("pvp").toDouble());
        } else {
            linea << ui->lineEdit_precio->text();
        }

        linea << ui->lineEdit_descuento->text();
        double totalLinea = linea.at(4).toDouble() * linea.at(2).toDouble()
                            * (1 - linea.at(5).toDouble() / 100);
        totalLinea = classFormatear.redondear(totalLinea, 2);
        linea << QString::number(totalLinea);

        if (ui->tableView->rowAt(0) < 0) {
            ticketNuevo(base.maxTicketPendiente(QSqlDatabase::database(conf->getConexionLocal()))
                        + 1);
        }
        actualizarLineaTicket(linea);
        actualizarParrillaVentas();
        aplicarPromocionesTicketActual();

        ui->lineEdit_Uds->setText("1");
        ui->lineEdit_descuento->setText("0");
        ui->lineEdit_desc->clear();
        ui->lineEdit_precio->clear();
        ui->lineEdit_cod->setFocus();
        ui->lineEdit_cod->clear();
    }
}

bool Tpv::cargarEncargo(QString codArticulo, double anticipo, int cantidad)
{
    // 1. Buscamos el producto para obtener sus datos (descripción, precio, etc)
    QSqlRecord registro = base.consulta_producto(conf->getConexionLocal(), codArticulo);
    if (registro.isEmpty()) {
        return false;
    }

    // 2. Si no hay ticket abierto, creamos uno
    if (modeloTicket->rowCount() == 0 && ui->tableView->rowAt(0) < 0) {
        ticketNuevo(base.maxTicketPendiente(QSqlDatabase::database(conf->getConexionLocal())) + 1);
    }

    // 3. Añadimos el artículo principal
    QList<QString> lineaArt;
    lineaArt << codArticulo;
    lineaArt << registro.value("descripcion").toString();
    lineaArt << QString::number(cantidad);
    lineaArt << registro.value("iva").toString();
    lineaArt << QString::number(registro.value("pvp").toDouble(), 'f', 2);
    lineaArt << "0"; // Descuento
    double totalLinea = registro.value("pvp").toDouble() * cantidad;
    lineaArt << QString::number(totalLinea, 'f', 2);

    if (!actualizarLineaTicket(lineaArt)) return false;

    // 4. Si hay anticipo, añadimos una línea negativa para descontarlo
    if (anticipo > 0) {
        QList<QString> lineaAnticipo;
        lineaAnticipo << "0"; // Código genérico o 0 para anticipos
        lineaAnticipo << "ANTICIPO ENCARGO: " + codArticulo;
        lineaAnticipo << "1"; // 1 unidad
        lineaAnticipo << "0"; // Sin IVA (ya se cobró en el anticipo original o se ajusta aquí)
        lineaAnticipo << QString::number(-anticipo, 'f', 2); // Precio negativo
        lineaAnticipo << "0"; // Descuento
        lineaAnticipo << QString::number(-anticipo, 'f', 2); // Total negativo

        if (!actualizarLineaTicket(lineaAnticipo)) return false;
    }

    actualizarParrillaVentas();
    ui->lineEdit_cod->setFocus();
    
    // Guardamos el ID del encargo para marcarlo como entregado cuando se cobre el ticket
    // Nota: Deberíamos extraer el ID si viene de cargarEncargo. 
    // He añadido una sobrecarga o modificado la firma para recibir el ID.
    return true;
}

bool Tpv::cargarEncargoConId(QString codArticulo, double anticipo, int cantidad, int idEncargo)
{
    // 1. Si no hay ticket abierto, creamos uno
    if (modeloTicket->rowCount() == 0 && ui->tableView->rowAt(0) < 0) {
        ticketNuevo(base.maxTicketPendiente(QSqlDatabase::database(conf->getConexionLocal())) + 1);
    }

    // 2. Consultar si existen líneas en la tabla encargos_lineas
    QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
    q.prepare("SELECT cod_articulo, descripcion, cantidad, pvp FROM encargos_lineas WHERE id_encargo = ?");
    q.bindValue(0, idEncargo);

    bool cargadoLineas = false;
    if (q.exec() && q.next()) {
        cargadoLineas = true;
        do {
            QString cArt = q.value("cod_articulo").toString();
            QString dArt = q.value("descripcion").toString();
            int cantArt = q.value("cantidad").toInt();
            double pvpArt = q.value("pvp").toDouble();

            QSqlRecord reg = base.consulta_producto(conf->getConexionLocal(), cArt);
            QString ivaStr = reg.value("iva").toString();
            if (ivaStr.isEmpty()) ivaStr = "21";

            QList<QString> lineaArt;
            lineaArt << cArt;
            lineaArt << dArt;
            lineaArt << QString::number(cantArt);
            lineaArt << ivaStr;
            lineaArt << QString::number(pvpArt, 'f', 2);
            lineaArt << "0"; // Descuento
            lineaArt << QString::number(cantArt * pvpArt, 'f', 2);

            actualizarLineaTicket(lineaArt);
        } while (q.next());
    }

    // Fallback para encargos legados con producto único
    if (!cargadoLineas) {
        cargarEncargo(codArticulo, 0, cantidad);
    }

    // 3. Añadir la línea del anticipo negativo a descontar
    if (anticipo > 0) {
        QList<QString> lineaAnticipo;
        lineaAnticipo << "0";
        lineaAnticipo << QString("ANTICIPO ENCARGO #%1").arg(idEncargo);
        lineaAnticipo << "1";
        lineaAnticipo << "0";
        lineaAnticipo << QString::number(-anticipo, 'f', 2);
        lineaAnticipo << "0";
        lineaAnticipo << QString::number(-anticipo, 'f', 2);

        actualizarLineaTicket(lineaAnticipo);
    }

    actualizarParrillaVentas();
    ui->lineEdit_cod->setFocus();
    this->idEncargoPendiente = idEncargo;
    return true;
}

/**
 * @brief Carga un pedido de WooCommerce en el TPV para cobrarlo y generar la factura web.
 *        Comprueba antes en local y en nube que no haya sido importado previamente.
 */
bool Tpv::cargarPedidoOnline(const PedidoOnlineParaTpv &pedido)
{
    if (pedido.wcOrderId <= 0 || pedido.lineas.isEmpty()) {
        QMessageBox::warning(this, tr("Pedido online no válido"),
                             tr("El pedido seleccionado no contiene líneas válidas para pasar al TPV."));
        return false;
    }

    QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());
    QString ticketPrevio;
    if (baseDatos::pedidoWebYaImportado(dbLoc, pedido.wcOrderId, &ticketPrevio)) {
        QMessageBox::warning(
            this, tr("Pedido ya importado"),
            tr("El pedido web #%1 ya fue pasado al TPV (Ticket #%2).")
                .arg(pedido.wcOrderNumber, ticketPrevio.isEmpty() ? QStringLiteral("?") : ticketPrevio));
        return false;
    }

    // Asignar cliente ANTES de abrir ticketNuevo() para que ticket_tmp guarde su idCliente real
    ui->lineEdit_cod_cliente->setText(QString::number(qMax(1, pedido.idCliente)));
    on_lineEdit_cod_cliente_editingFinished();

    // Si hay una venta abierta con líneas, abrir un nuevo ticket pendiente para no mezclarlas
    if (modeloTicket && modeloTicket->rowCount() > 0) {
        ticketNuevo(base.maxTicketPendiente(dbLoc) + 1);
    } else {
        base.actualizarClienteTicketTmp(ticketActual, qMax(1, pedido.idCliente));
        recuperarTicketsPendientes();
    }

    // Insertar líneas de productos, gastos de envío y comisiones
    int lineasFallidas = 0;
    QStringList detalleFallos;
    for (const LineaPedidoOnlineTpv &lin : pedido.lineas) {
        QList<QString> lineaTpv;
        const QString codSeg = lin.cod.trimmed().isEmpty() ? QStringLiteral("0") : lin.cod.trimmed().left(13);
        const QString descSeg = lin.descripcion.trimmed().left(50);
        lineaTpv << codSeg;
        lineaTpv << descSeg;
        lineaTpv << QString::number(qMax(1, lin.cantidad));
        lineaTpv << QString::number(lin.iva);
        lineaTpv << QString::number(lin.precioUnitarioConIva, 'f', 2);
        lineaTpv << QStringLiteral("0"); // Descuento ya incluido en el precio neto de línea
        lineaTpv << QString::number(lin.totalLinea, 'f', 2);
        if (!actualizarLineaTicket(lineaTpv)) {
            ++lineasFallidas;
            detalleFallos << descSeg;
            qWarning() << "No se pudo insertar línea del pedido web #" << pedido.wcOrderNumber
                       << ":" << lin.descripcion;
        }
    }

    m_pedidosWebPorTicketTmp.insert(ticketActual, pedido);
    actualizarParrillaVentas();
    setWindowTitle(tr("TPV — Pedido Web #%1").arg(pedido.wcOrderNumber));
    ui->lineEdit_cod->setFocus();

    if (lineasFallidas > 0) {
        QMessageBox::warning(
            this, tr("Líneas no cargadas"),
            tr("El pedido web #%1 se ha cargado, pero %2 línea(s) no se pudieron insertar:\n• %3\n\n"
               "Revisa el total antes de cobrar.")
                .arg(pedido.wcOrderNumber)
                .arg(lineasFallidas)
                .arg(detalleFallos.join(QStringLiteral("\n• "))));
    } else {
        QMessageBox::information(
            this, tr("Pedido web cargado en TPV"),
            tr("Se ha cargado el pedido web #%1 (%2 líneas · Total web: %3 €).\n\n"
               "Pulsa Cobrar → Factura para registrar la venta, generar la factura con la "
               "plantilla web y marcar el pedido como Completado en WooCommerce.")
                .arg(pedido.wcOrderNumber)
                .arg(pedido.lineas.size())
                .arg(pedido.totalWeb, 0, 'f', 2));
    }
    return true;
}

void Tpv::keyPressEvent(QKeyEvent *e)
{
    switch (e->key()) {
    case Qt::Key_F5:
        ui->lineEdit_Uds->setFocus();
        ui->lineEdit_Uds->selectAll();
        break;

    case Qt::Key_F6:
        ui->lineEdit_precio->setFocus();
        ui->lineEdit_precio->selectAll();
        break;

    case Qt::Key_F7:
        ui->lineEdit_descuento->setFocus();
        ui->lineEdit_descuento->selectAll();
        break;

    case Qt::Key_F1:
    {
        QMap<QString, QVariant> config = base.leerConfiguracion();
        QString id = config.value("vendedor_f1").toString();
        int index = ui->comboBox_vendedor->findData(id);
        if (index != -1)
            ui->comboBox_vendedor->setCurrentIndex(index);
        break;
    }
    
    case Qt::Key_F2:
    {
        QMap<QString, QVariant> config = base.leerConfiguracion();
        QString id = config.value("vendedor_f2").toString();
        int index = ui->comboBox_vendedor->findData(id);
        if (index != -1)
            ui->comboBox_vendedor->setCurrentIndex(index);
        break;
    }
    
    case Qt::Key_F3:
    {
        QMap<QString, QVariant> config = base.leerConfiguracion();
        QString id = config.value("vendedor_f3").toString();
        int index = ui->comboBox_vendedor->findData(id);
        if (index != -1)
            ui->comboBox_vendedor->setCurrentIndex(index);
        break;
    }
    
    case Qt::Key_F4:
    {
        QMap<QString, QVariant> config = base.leerConfiguracion();
        QString id = config.value("vendedor_f4").toString();
        int index = ui->comboBox_vendedor->findData(id);
        if (index != -1)
            ui->comboBox_vendedor->setCurrentIndex(index);
        break;
    }

    case Qt::Key_F8:
        emit on_btn_cobrar_clicked();
        break;
    }
    //Tpv::keyPressEvent(e);
}

void Tpv::on_btn_anadir_clicked()
{
    emit on_lineEdit_cod_returnPressed();
}

void Tpv::on_btn_borrar_clicked()
{
    const QModelIndex idx = ui->tableView->currentIndex();
    if (!idx.isValid()) {
        return;
    }
    const int idLineaTmp = modeloTicket->record(idx.row()).value(0).toInt();
    const bool eraAuto =
        MotorPromociones::esLineaAutoPromo(conf->getConexionLocal(), idLineaTmp);
    modeloTicket->removeRow(idx.row());
    MotorPromociones::eliminarRegistroLinea(conf->getConexionLocal(), idLineaTmp);
    actualizarParrillaVentas();
    // Si el cajero borra una línea automática (regalo o dto), respetar su decisión
    // sin reinsertarla inmediatamente; si borra un producto normal, recalcular promos.
    if (!eraAuto) {
        aplicarPromocionesTicketActual();
    }
}

void Tpv::on_lineEdit_desc_returnPressed()
{
    consulta = base.buscarProducto(QSqlDatabase::database(conf->getConexionLocal()),
                                   "articulos",
                                   ui->lineEdit_desc->text());
    consulta.first();
    BuscarProducto buscarDlg(this, consulta);
    buscarDlg.exec();
    ui->lineEdit_cod->setText(buscarDlg.resultado);
    emit on_lineEdit_cod_returnPressed();
}

// Slot para el botón Buscar por Notas en el TPV
void Tpv::on_btn_buscar_notas_clicked()
{
    // Realizar la búsqueda inteligente multitérmino por notas a partir del texto ingresado en lineEdit_desc
    consulta = base.buscarPorNotas(QSqlDatabase::database(conf->getConexionLocal()),
                                   ui->lineEdit_desc->text());
    consulta.first();
    BuscarPorNotas *buscarNotas = new BuscarPorNotas(this, consulta);
    if (buscarNotas->exec() == QDialog::Accepted) {
        // Establecer el código del artículo seleccionado y simular Enter para agregarlo al ticket
        ui->lineEdit_cod->setText(buscarNotas->resultado);
        emit on_lineEdit_cod_returnPressed();
    }
    delete buscarNotas;
}

void Tpv::on_btn_cobrar_clicked()
{
    tabla = "tickets";

    QStringList confTicket = base.recuperarConfigTicket(conf->getConexionLocal());
    if (confTicket.size() >= 5) {
        QFile cajon(confTicket.value(3));
        qDebug() << confTicket.value(3);
        if (cajon.open(QIODevice::WriteOnly)) {
            QTextStream codigoApertura(&cajon);
            QString codApertura = confTicket.value(4);
            qDebug() << codApertura;
            QStringList cadaCodApertura = codApertura.split(",", Qt::SkipEmptyParts);
            for (int i = 0; i < cadaCodApertura.size(); ++i) {
                codigoApertura << char(cadaCodApertura.at(i).toInt());
            }
            cajon.close();
        }
    } else {
        qWarning() << "Tpv::on_btn_cobrar_clicked: configuración de ticket incompleta.";
    }
    qDebug() << "Finalizado apertura cajon";

    if (modeloTicket->rowCount() == 0) {
        QMessageBox::information(this, "Ticket vacio", "No hay productos en el ticket");
        return;
    }

    totalizacion = new totalizar(QString::number(calcularPrecioTotal()), vale, this);

    QStringList lineaTicket, totalTicket;
    totalTicket.clear();

    if (totalizacion->exec() != totalizacion->Accepted) {
        delete totalizacion;
        totalizacion = nullptr;
        return;
    }

    // Recoger fechas de caducidad de devoluciones ANTES de abrir la transacción
    // para no mantener bloqueos FOR UPDATE mientras el usuario interactúa.
    QMap<int, QPair<QString, QString>> fechasDevolucion;
    for (int i = 0; i < modeloTicket->rowCount(); ++i) {
        int cantLinea = modeloTicket->record(i).value(4).toInt();
        if (cantLinea < 0) {
            QString desc = modeloTicket->record(i).value(3).toString();
            DialogFecha fechaCaducidad(desc, this);
            fechaCaducidad.exec();
            QString fecha = (fechaCaducidad.fecha.isValid() && fechaCaducidad.fecha > QDate::currentDate())
                                ? fechaCaducidad.fecha.toString("yyyy-MM-dd")
                                : QDate::currentDate().addYears(1).toString("yyyy-MM-dd");
            fechasDevolucion.insert(i, qMakePair(fecha, fechaCaducidad.lote));
        }
    }

    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    if (!db.transaction()) {
        QMessageBox::critical(this,
                              "Error",
                              "No se pudo iniciar la transacción de venta. "
                                  + db.lastError().text());
        return;
    }

    // Obtener el número de ticket de forma atómica dentro de la transacción.
    // FOR UPDATE bloquea las tablas tickets/ticketss hasta que se haga commit,
    // evitando que dos puestos obtengan el mismo número.
    ticket = base.obtenerSiguienteTicketAtomico(db);

    QString serie = QString::number(ticket);

    const bool esPedidoWebActual =
        m_pedidosWebPorTicketTmp.contains(ticketActual)
        && m_pedidosWebPorTicketTmp.value(ticketActual).wcOrderId > 0;

    if (totalizacion->valeUsado || esPedidoWebActual) {
        // Un ticket con vale o procedente de un pedido web nunca puede ir a Serie B
        totalizacion->facturacion = "0";
    }

    if (totalizacion->facturacion == "1"
        && base.existeDatoEnTabla(QSqlDatabase::database(conf->getConexionLocal()),
                                  "ticketss",
                                  "ticket",
                                  QString::number(ticket))
               == false) {
        serie = "B" + QString::number(ticket);
        tabla = "ticketss";
    }
    QString ticketImpresion = QString::number(ticket);

    QString vfXmlPendiente;
    QString vfNumSeriePendiente;
    QString vfHashPendiente;
    VeriFactuConfig vfConfigPendiente;
    int vfModoPendiente = 0;

    bool descontarStockTicket = true;
    if (esPedidoWebActual) {
        descontarStockTicket = WooCommerceClient::cargarConfiguracion().descontarStockAlImportar;
    }

    try {
        if (!grabarLineasTicket(serie, fechasDevolucion, descontarStockTicket)) {
            throw std::runtime_error("Error al grabar las lineas del ticket");
        }
        // Confirmar el consumo global de cupos/unidades de promociones aplicadas
        if (!esPedidoWebActual) {
            MotorPromociones::confirmarConsumoTicket(conf->getConexionLocal(), ticketActual);
        }
        if (totalizacion->valeUsado) {
            usarVale(serie, idVale, vale);
        }
        totalTicket.append(recopilarDatosTicket());
        totalTicket.append(QString::number(totalizacion->descuento));
        totalTicket.append(QString::number(totalizacion->total));
        totalTicket.append(QString::number(totalizacion->formaPago));
        totalTicket.append(totalizacion->facturacion);
        totalTicket.append(QString::number(totalizacion->entrega));
        totalTicket.append(QString::number(totalizacion->cambio));

        if (totalizacion->facturacion == "0") {
            tabla = "tickets";
            ticketImpresion = QString::number(ticket);
            // Ya no se incrementa ticket manualmente: se obtiene atómicamente
            // de la BD al inicio de cada transacción de cobro.
        }

        if (!base.grabarTicket(conf->getConexionLocal(), tabla, totalTicket)) {
            throw std::runtime_error("Error al grabar el ticket");
        }
        // --- Integración VeriFactu ---
        // Con la tecla F2 (venta especial/B), el ticket se graba en la tabla 'ticketss'
        // en lugar de 'tickets'. Para cumplir con los requisitos y evitar errores de
        // restricción de clave foránea en la tabla verifactu_logs (que apunta a 'tickets'),
        // no procesamos VeriFactu para ventas que no vayan a la tabla oficial 'tickets'.
        VeriFactuConfig vfConfig = verifactuClass::cargarConfiguracion();
        if (vfConfig.modo != 0 && tabla == "tickets") { // 1 = VeriFactu (remisión), 2 = No VeriFactu (local)
            // Obtener los datos del último registro VeriFactu de forma atómica
            // (FOR UPDATE) dentro de la transacción para que otro puesto espere
            // si está cobrando simultáneamente, evitando romper la cadena de hashes.
            QStringList ultimoRegistro = base.obtenerUltimoRegistroVerifactuAtomico(db);
            QString ultimoHash = ultimoRegistro.value(0);
            QString numSerieAnterior = ultimoRegistro.value(1);
            QString fechaAnteriorAEAT;
            if (!ultimoRegistro.value(2).isEmpty()) {
                QDate fechaAnterior = QDate::fromString(ultimoRegistro.value(2).left(10), "yyyy-MM-dd");
                if (fechaAnterior.isValid())
                    fechaAnteriorAEAT = fechaAnterior.toString("dd-MM-yyyy");
            }
            QString fechaHoraGen = verifactuClass::obtenerFechaHoraHusoActual();
            
            // Serie y número de factura
            QString numSerie = serie;
            
            // Fecha de expedición formateada como DD-MM-YYYY
            QDate dateExp = QDate::fromString(totalTicket.at(3), "yyyy-MM-dd");
            QString fechaExpAEAT = dateExp.isValid() ? dateExp.toString("dd-MM-yyyy") : QDate::currentDate().toString("dd-MM-yyyy");
            
            // Tipo de factura: F2 (factura simplificada / ticket sin bloque Destinatarios)
            const QString tipoFacturaAEAT = QStringLiteral("F2");
            
            // Formatear bases e importes para el hash de la AEAT
            QString baseStr = verifactuClass::formatearDecimalAEAT(totalTicket.at(5).toDouble());
            QString ivaStr = verifactuClass::formatearDecimalAEAT(totalTicket.at(6).toDouble());
            QString totalStr = verifactuClass::formatearDecimalAEAT(totalTicket.at(8).toDouble());
            
            // Calcular el hash oficial de alta
            QString hashFactura = verifactuClass::calcularHuellaAlta(
                vfConfig.emisorNif,
                numSerie,
                fechaExpAEAT,
                tipoFacturaAEAT,
                ivaStr,
                totalStr,
                ultimoHash,
                fechaHoraGen
            );
            
            // Generar el XML oficial de alta de facturación con desglose multirate de IVA
            QList<verifactuClass::DesgloseIva> desglosesIva = recopilarDesglosesIva();
            QString xmlContent = verifactuClass::generarXmlAlta(
                vfConfig,
                numSerie,
                fechaExpAEAT,
                totalTicket.at(4), // hora
                totalTicket.at(5).toDouble(), // base
                totalTicket.at(6).toDouble(), // iva
                totalTicket.at(8).toDouble(), // total
                tipoFacturaAEAT,
                ultimoHash,
                hashFactura,
                fechaHoraGen,
                numSerieAnterior,
                fechaAnteriorAEAT,
                desglosesIva
            );
            
            // En la transacción solo guardamos el registro VeriFactu con estado
            // inicial (EstadoPendiente en modo 1, EstadoLocal en modo 2). La
            // llamada HTTPS a la AEAT o escritura en disco se hace DESPUÉS del
            // commit() para no retener locks ni bloquear la UI.
            int estadoEnvio = (vfConfig.modo == 1)
                                  ? verifactuClass::EstadoPendiente
                                  : verifactuClass::EstadoLocal;
            if (vfConfig.modo == 1 || vfConfig.modo == 2) {
                vfModoPendiente = vfConfig.modo;
                vfConfigPendiente = vfConfig;
                vfXmlPendiente = xmlContent;
                vfNumSeriePendiente = numSerie;
                vfHashPendiente = hashFactura;
            }
            
            // Registrar los datos en la tabla verifactu_logs de la base de datos
            if (base.registrarTickeckVerifactu(
                    conf->getConexionLocal(),
                    totalTicket.at(0).toInt(),
                    totalTicket.at(3),
                    totalTicket.at(4),
                    hashFactura,
                    ultimoHash,
                    xmlContent, // Guardamos el XML completo en cadena_firmada
                    totalTicket.at(1).toInt(),
                    estadoEnvio
                ) == "") {
                throw std::runtime_error("Error al grabar VeriFactuLog");
            }
        }

        if (!db.commit()) {
            throw std::runtime_error("Error al confirmar la transacción: "
                                     + db.lastError().text().toStdString());
        }

        // Si se usó un vale, propagar su estado USADO a la nube DESPUÉS del commit() local
        if (totalizacion->valeUsado) {
            QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
            if (dbNube.isOpen()) {
                QSqlQuery qUuid(QSqlDatabase::database(conf->getConexionLocal()));
                qUuid.prepare("SELECT vale_uuid FROM vales WHERE idvales = ?");
                qUuid.addBindValue(idVale);
                if (qUuid.exec() && qUuid.first()) {
                    const QString uuid = qUuid.value(0).toString();
                    QSqlQuery qNubeUpdate(dbNube);
                    qNubeUpdate.prepare(
                        "UPDATE vales SET estado = 2, fechaUso = CURRENT_DATE() WHERE vale_uuid = ?");
                    qNubeUpdate.addBindValue(uuid);
                    if (!qNubeUpdate.exec()) {
                        qWarning() << "Error al marcar vale UUID" << uuid
                                   << "en la nube:" << qNubeUpdate.lastError().text();
                    }
                }
            }
        }

        // Remisión VeriFactu / guardado en disco DESPUÉS del commit()
        if (vfModoPendiente == 1 && !vfXmlPendiente.isEmpty()) {
            const QString dbHost = db.hostName();
            const int dbPort = db.port();
            const QString dbName = db.databaseName();
            const QString dbUser = db.userName();
            const QString dbPass = db.password();
            const QString usuarioAct = conf ? conf->getUsuario() : QString();
            QThreadPool::globalInstance()->start([vfXmlPendiente, vfConfigPendiente, vfNumSeriePendiente,
                               vfHashPendiente, dbHost, dbPort, dbName, dbUser, dbPass,
                               usuarioAct]() {
                QString errStr;
                int resultadoEnvio =
                    verifactuClass::enviarAEAT(vfXmlPendiente, vfConfigPendiente, errStr);
                int nuevoEstado = verifactuClass::EstadoEnviado;
                if (resultadoEnvio == verifactuClass::EstadoPendiente) {
                    nuevoEstado = verifactuClass::EstadoPendiente;
                    qWarning() << "Error en la remisión VeriFactu a la AEAT:" << errStr;
                } else if (resultadoEnvio == verifactuClass::EstadoAceptadoConErrores) {
                    nuevoEstado = verifactuClass::EstadoAceptadoConErrores;
                    qWarning() << "AEAT aceptó con errores el ticket"
                               << vfNumSeriePendiente << ":" << errStr;
                } else {
                    qDebug() << "Ticket" << vfNumSeriePendiente
                             << "remitido con éxito a la AEAT.";
                }

                QString connBg = QString("VeriFactuBg_%1")
                                     .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
                {
                    QSqlDatabase dbBg = QSqlDatabase::addDatabase("QMYSQL", connBg);
                    dbBg.setHostName(dbHost);
                    dbBg.setPort(dbPort);
                    dbBg.setDatabaseName(dbName);
                    dbBg.setUserName(dbUser);
                    dbBg.setPassword(dbPass);
                    if (dbBg.open()) {
                        QSqlQuery qUpd(dbBg);
                        qUpd.prepare(
                            "UPDATE verifactu_logs SET estado_envio = ? WHERE hash_actual = ?");
                        qUpd.bindValue(0, nuevoEstado);
                        qUpd.bindValue(1, vfHashPendiente);
                        qUpd.exec();

                        if (nuevoEstado != verifactuClass::EstadoEnviado) {
                            QSqlQuery qLog(dbBg);
                            qLog.prepare(
                                "INSERT INTO logs (categoria, usuario, mensaje) "
                                "VALUES (?, ?, ?)");
                            qLog.bindValue(0, "VeriFactuError");
                            qLog.bindValue(1, usuarioAct);
                            qLog.bindValue(2, QString("Ticket %1: %2")
                                                  .arg(vfNumSeriePendiente, errStr));
                            qLog.exec();
                        }
                        dbBg.close();
                    }
                }
                QSqlDatabase::removeDatabase(connBg);
            });
        } else if (vfModoPendiente == 2 && !vfXmlPendiente.isEmpty()) {
            QString dirCopia = base.devolverDirectorio("cseg");
            if (dirCopia.isEmpty() || !QDir(dirCopia).exists()) {
                dirCopia = QCoreApplication::applicationDirPath() + "/verifactu_xml";
            } else {
                dirCopia += "/verifactu_xml";
            }
            QDir().mkpath(dirCopia);
            QString fileXmlPath = QString("%1/%2.xml").arg(dirCopia, vfNumSeriePendiente);
            QFile file(fileXmlPath);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                file.write(vfXmlPendiente.toUtf8());
                file.close();
            } else {
                qWarning() << "No se pudo guardar el XML de VeriFactu localmente en:"
                           << fileXmlPath;
            }
        }

        // Subida asíncrona del ticket y sus líneas a la base de datos central en la nube (nubeCervantes).
        // Solo se sube directamente a tickets_nube si pertenece a la serie oficial ("tickets").
        if (tabla == "tickets") {
            int idTiendaLocal = conf ? conf->getIdTienda() : 1;
            int nTicketCreado = totalTicket.at(0).toInt();
            QString fechaTkt = totalTicket.at(3);
            QString horaTkt = totalTicket.at(4);
            // Índices reales en totalTicket: 5=Base, 6=IVA, 7=Descuento, 8=Total, 9=FormaPago, 10=Facturacion/Cobrado, 11=Entrega, 12=Cambio
            double baseImporte = totalTicket.at(5).toDouble();
            double ivaImporte = totalTicket.at(6).toDouble();
            double descuentoImporte = totalTicket.at(7).toDouble();
            double totalImporte = totalTicket.at(8).toDouble();
            int fpagoTkt = totalTicket.at(9).toInt();
            int cobradoTkt = totalTicket.size() > 10 ? totalTicket.at(10).toInt() : 0;
            double entregaTkt = totalTicket.size() > 11 ? totalTicket.at(11).toDouble() : totalImporte;
            double cambioTkt = totalTicket.size() > 12 ? totalTicket.at(12).toDouble() : 0.0;
            int clienteTkt = totalTicket.at(2).toInt();
            int usuarioTkt = totalTicket.at(1).toInt();

            // Leer las líneas recién grabadas en lineasticket para disponer de su id_local real
            QList<QVariantMap> lineasSubir;
            QSqlQuery qLin(db);
            qLin.prepare("SELECT id, cod, descripcion, cantidad, precio, iva, descuento, totallinea "
                         "FROM lineasticket WHERE nticket = ?");
            qLin.addBindValue(serie);
            if (qLin.exec()) {
                while (qLin.next()) {
                    QVariantMap lm;
                    lm["id_local"] = qLin.value("id").toInt();
                    lm["cod"] = qLin.value("cod").toString();
                    lm["descripcion"] = qLin.value("descripcion").toString();
                    lm["cantidad"] = qLin.value("cantidad").toDouble();
                    lm["precio"] = qLin.value("precio").toDouble();
                    lm["iva"] = qLin.value("iva").toDouble();
                    lm["descuento"] = qLin.value("descuento").toDouble();
                    lm["totallinea"] = qLin.value("totallinea").toDouble();
                    lineasSubir.append(lm);
                }
            }

            QThreadPool::globalInstance()->start([idTiendaLocal, nTicketCreado, fechaTkt, horaTkt, totalImporte, fpagoTkt, clienteTkt, usuarioTkt, lineasSubir,
                               baseImporte, ivaImporte, descuentoImporte, cobradoTkt, entregaTkt, cambioTkt]() {
                baseDatos::subirTicketNube(idTiendaLocal, nTicketCreado, fechaTkt, horaTkt, totalImporte, fpagoTkt, clienteTkt, usuarioTkt,
                                           lineasSubir, baseImporte, ivaImporte, descuentoImporte, cobradoTkt, entregaTkt, cambioTkt);
            });
        }

        // Si veníamos de cobrar un encargo, ahora que el ticket se ha grabado, lo marcamos como entregado y borramos su nota
        if (idEncargoPendiente > 0) {
            QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
            q.prepare("UPDATE encargos SET estado = 'Entregado' WHERE id_encargo = ?");
            q.bindValue(0, idEncargoPendiente);
            if (q.exec()) {
                qDebug() << "Encargo ID" << idEncargoPendiente << "marcado como ENTREGADO tras cobro de ticket.";
            }

            // Borrar la nota correspondiente al encargo en la tabla de notas
            QSqlQuery qNota(QSqlDatabase::database(conf->getConexionLocal()));
            qNota.prepare("DELETE FROM notas WHERE titulo LIKE ? OR descripcion LIKE ?");
            QString patronNota = QString("%Encargo #%1%").arg(idEncargoPendiente);
            qNota.bindValue(0, patronNota);
            qNota.bindValue(1, patronNota);
            if (qNota.exec()) {
                qDebug() << "Nota asociada al encargo #" << idEncargoPendiente << "eliminada tras el cobro del ticket.";
            }

            idEncargoPendiente = 0; // Reset para el siguiente ticket
        }

        // Si el ticket procede de un pedido de WooCommerce: registrarlo ANTES de ImprimirFactura
        // (para que se use la plantilla PDF web) y marcar el pedido como Completado en WooCommerce.
        if (m_pedidosWebPorTicketTmp.contains(ticketActual)
            && m_pedidosWebPorTicketTmp.value(ticketActual).wcOrderId > 0) {
            const PedidoOnlineParaTpv pedCobrado = m_pedidosWebPorTicketTmp.take(ticketActual);
            DatosPedidoWebTicket regWeb;
            regWeb.wcOrderId = pedCobrado.wcOrderId;
            regWeb.wcOrderNumber = pedCobrado.wcOrderNumber;
            regWeb.nticket = ticketImpresion;
            regWeb.idCliente = ui->lineEdit_cod_cliente->text().toInt() > 0
                                   ? ui->lineEdit_cod_cliente->text().toInt()
                                   : qMax(1, pedCobrado.idCliente);
            regWeb.fechaPedido = pedCobrado.fechaPedido.isEmpty()
                                     ? QDate::currentDate().toString("yyyy-MM-dd")
                                     : pedCobrado.fechaPedido;
            regWeb.totalWeb = pedCobrado.totalWeb;
            regWeb.metodoPagoWeb = pedCobrado.metodoPagoWeb;
            regWeb.envioTexto = pedCobrado.envioTexto;
            regWeb.estadoWcFinal = QStringLiteral("completed");

            if (!baseDatos::registrarPedidoWebImportado(
                    QSqlDatabase::database(conf->getConexionLocal()), regWeb)) {
                QMessageBox::warning(
                    this, tr("Aviso pedido web"),
                    tr("El ticket #%1 se grabó correctamente, pero no se pudo registrar el "
                       "pedido web #%2 en la tabla de control local.")
                        .arg(ticketImpresion, pedCobrado.wcOrderNumber));
            }

            const WooCommerceConfig cfgWc = WooCommerceClient::cargarConfiguracion();
            if (cfgWc.habilitado && cfgWc.tieneCredenciales()) {
                if (!m_wcClient) {
                    m_wcClient = new WooCommerceClient(cfgWc, this);
                } else {
                    m_wcClient->setConfiguracion(cfgWc);
                }
                QPointer<Tpv> self(this);
                const int orderIdWc = pedCobrado.wcOrderId;
                const QString orderNumWc = pedCobrado.wcOrderNumber;
                m_wcClient->actualizarEstadoPedido(
                    orderIdWc, QStringLiteral("completed"),
                    [self, orderIdWc, orderNumWc](const WooCommerceRespuesta &wcResp) {
                        if (!wcResp.ok) {
                            qWarning() << "Error marcando pedido WC #" << orderIdWc
                                       << "como completed:" << wcResp.error;
                            if (self) {
                                QMessageBox::warning(
                                    self, tr("Aviso WooCommerce"),
                                    tr("La factura se generó correctamente, pero no se pudo marcar el "
                                       "pedido web #%1 como Completado:\n%2\n\n"
                                       "Puedes marcarlo manualmente desde Tienda Online → Pedidos Online.")
                                        .arg(orderNumWc, wcResp.error));
                            }
                        } else {
                            qDebug() << "Pedido WC #" << orderIdWc
                                     << "marcado como completed tras cobro en TPV.";
                        }
                    });
            }

            setWindowTitle(tr("TPV"));
            emit pedidoOnlineFacturado(pedCobrado.wcOrderId, ticketImpresion);
        }

    } catch (const std::exception &e) {
        db.rollback();
        QMessageBox::critical(this, "ERROR", QString::fromStdString(e.what()));
        delete totalizacion;
        totalizacion = nullptr;
        return;
    }
    // for (int i = 0; i < modeloTicket->rowCount(); i++) {
    //     lineaTicket.clear();
    //     lineaTicket.append(serie);
    //     for (int x = 2; x < modeloTicket->columnCount(); ++x) {
    //         lineaTicket.append(modeloTicket->record(i).value(x).toString());
    //     }
    //     lineaTicket.append(QDate::currentDate().toString("yyyy-MM-dd"));
    //     lineaTicket.append(QTime::currentTime().toString("hh:mm"));
    //     QString dato;
    //     dato = lineaTicket.at(3);
    //     dato = formatearCadena(dato, 3);
    //     qDebug() << dato;
    //     dato = lineaTicket.at(2);
    //     dato = formatearCadena(dato, 20);
    //     qDebug() << dato;
    //     dato = lineaTicket.at(5);
    //     dato = formatearCadena(dato, 6);
    //     dato.clear();
    //     dato = lineaTicket.at(6);
    //     dato = formatearCadena(dato, 3);
    //     dato.clear();
    //     dato = lineaTicket.at(7);
    //     dato = formatearCadena(" " + dato, 6);
    //     dato.clear();
    //     qDebug() << lineaTicket;
    //     base.grabarLineaTicket(lineaTicket);
    //     if (lineaTicket.at(3).toInt() < 0) {
    //         DialogFecha *fechaCaducidad = new DialogFecha(lineaTicket.at(2));
    //         fechaCaducidad->exec();
    //         QString fecha = fechaCaducidad->fecha.toString("yyyy-MM-dd");
    //         QString lote = fechaCaducidad->lote;
    //         QString idLote = base.idLote(conf->getConexionLocal(),
    //                                      lineaTicket.at(1),
    //                                      lote,
    //                                      fecha);
    //         qDebug() << lote;
    //         if (idLote != "0") {
    //             base.aumentarLote(conf->getConexionLocal(),
    //                               idLote,
    //                               abs(lineaTicket.at(3).toInt()));
    //             qDebug() << "Error al devolver el producto lote";
    //         } else {
    //             base.crearLote(conf->getConexionLocal(),
    //                            lineaTicket.at(1),
    //                            lote,
    //                            fecha,
    //                            QString::number(abs(lineaTicket.at(3).toInt())));
    //             qDebug() << "Crear lote";
    //         }
    //     } else {
    //         base.descontarArticulo(lineaTicket.at(1), lineaTicket.at(3).toInt());
    //     }
    //     base.actualizarFechaVentaArticulo(lineaTicket.at(1),
    //                                       QDate::currentDate().toString("yyyy-MM-dd"));
    // }

    emit on_pushButtonBorrarTodo_clicked();
    //        impresora.close();
    if (totalizacion->ticket == true && totalizacion->factura == false) {
        //        system("less ./ticket.txt >> /dev/lp0");
        ImprimirTicket(ticketImpresion, "ticket", totalizacion->noTicketRegalo, tabla == "ticketss");
    } else if (totalizacion->factura == true) {
        ImprimirFactura(ticketImpresion, tabla == "ticketss", this);
    }
    delete totalizacion;
    totalizacion = nullptr;
}

void Tpv::on_tableViewTicketsPendientes_clicked(const QModelIndex &index)
{
    QModelIndex indice = modeloTicketPendiente->index(index.row(), 0);
    QString dato = modeloTicketPendiente->data(indice, Qt::EditRole).toString();
    cambiarTicket(dato.toInt());

    indice = modeloTicketPendiente->index(index.row(), 3);
    ui->lineEdit_cod_cliente->setText(modeloTicketPendiente->data(indice, Qt::EditRole).toString());
    emit on_lineEdit_cod_cliente_editingFinished();

    indice = modeloTicketPendiente->index(index.row(), 4);
    QString idVendedor = modeloTicketPendiente->data(indice, Qt::EditRole).toString();
    int idxCombo = ui->comboBox_vendedor->findData(idVendedor);
    if (idxCombo >= 0) {
        ui->comboBox_vendedor->setCurrentIndex(idxCombo);
    }
    ui->lineEdit_cod->setFocus();
}

void Tpv::on_pushButtonBorrarTodo_clicked()
{
    for (int i = modeloTicket->rowCount() - 1; i >= 0; --i) {
        modeloTicket->removeRow(i);
    }
    base.borrarTicketTmp(ticketActual);
    MotorPromociones::limpiarRegistrosTicket(conf->getConexionLocal(), ticketActual);
    m_pedidosWebPorTicketTmp.remove(ticketActual);
    recuperarTicketsPendientes();
    cambiarTicket(ticketActualizado());

    // Restaurar cliente y vendedor del ticket pendiente que quede activo (o Cliente Contado 1)
    QString codCliActivo = QStringLiteral("1");
    QString idVendedorActivo;
    for (int r = 0; r < modeloTicketPendiente->rowCount(); ++r) {
        if (modeloTicketPendiente->data(modeloTicketPendiente->index(r, 0), Qt::EditRole).toInt()
            == ticketActual) {
            codCliActivo =
                modeloTicketPendiente->data(modeloTicketPendiente->index(r, 3), Qt::EditRole).toString();
            idVendedorActivo =
                modeloTicketPendiente->data(modeloTicketPendiente->index(r, 4), Qt::EditRole).toString();
            break;
        }
    }
    ui->lineEdit_cod_cliente->setText(codCliActivo.isEmpty() ? QStringLiteral("1") : codCliActivo);
    emit on_lineEdit_cod_cliente_editingFinished();
    if (!idVendedorActivo.isEmpty()) {
        int idxCombo = ui->comboBox_vendedor->findData(idVendedorActivo);
        if (idxCombo >= 0) {
            ui->comboBox_vendedor->setCurrentIndex(idxCombo);
        }
    }

    actualizarParrillaVentas();
}

void Tpv::on_btn_modificar_clicked()
{
    ticketActual = base.maxTicketPendiente(QSqlDatabase::database(conf->getConexionLocal())) + 1;
    actualizarParrillaVentas();
    ui->lineEdit_cod_cliente->setText("1");
    emit on_lineEdit_cod_cliente_editingFinished();
    ui->lineEdit_cod->clear();
    ui->lineEdit_cod->setFocus();
}

void Tpv::on_lineEdit_cod_cliente_editingFinished() {
    QString nombreCliente;
    nombreCliente = base.nombreCliente(ui->lineEdit_cod_cliente->text());
    if (nombreCliente == "Sin asignar") {
        QMessageBox msgbox(this);
        msgbox.setText("Crear cliente");
        msgbox.setInformativeText("Ese cliente no existe. \n¿Desea Crearlo?");
        msgbox.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
        msgbox.setDefaultButton(QMessageBox::Cancel);
        if (msgbox.exec() == QMessageBox::Ok) {
            Clientes clienDlg(this, ui->lineEdit_cod_cliente->text());
            clienDlg.exec();
            ui->lineEdit_nobre_cliente->setText(
                base.nombreCliente(ui->lineEdit_cod_cliente->text()));

        } else {
            ui->lineEdit_cod_cliente->setText("1");
            ui->lineEdit_nobre_cliente->setText(
                base.nombreCliente(ui->lineEdit_cod_cliente->text()));
        }
    } else {
        ui->lineEdit_nobre_cliente->setText(nombreCliente);
    }
    descuentoCliente = base.descuentoCliente(ui->lineEdit_cod_cliente->text());
    vale = base.valeCliente(conf->getConexionLocal(), ui->lineEdit_cod_cliente->text());
    qDebug() << vale;
    if (vale > 0) {
        ui->labelVale->setNum(vale);
        idVale = base.idVale(conf->getConexionLocal(), ui->lineEdit_cod_cliente->text());
    } else {
        ui->labelVale->setNum(0);
        idVale = 0;
    }

    // Persistir el cambio de cliente en ticket_tmp para que se conserve al cambiar entre tickets
    const int idCliActual = ui->lineEdit_cod_cliente->text().toInt();
    if (ticketActual > 0 && idCliActual > 0
        && base.actualizarClienteTicketTmp(ticketActual, idCliActual)) {
        recuperarTicketsPendientes();
    }

    // Reevaluar promociones exclusivas de fidelidad al cambiar de cliente
    if (modeloTicket && modeloTicket->rowCount() > 0) {
        aplicarPromocionesTicketActual();
    }

    ui->lineEdit_cod->setFocus();
}

void Tpv::abrirBusquedaAvanzadaClientes(const QString &filtroInicial)
{
    QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
    if (!q.exec("SELECT * FROM clientes ORDER BY nombre ASC, apellidos ASC")) {
        qWarning() << "Error cargando clientes para búsqueda avanzada:" << q.lastError().text();
        return;
    }
    BuscarCliente buscarDlg(this, std::move(q));
    if (!filtroInicial.trimmed().isEmpty()) {
        buscarDlg.establecerFiltroInicial(filtroInicial.trimmed());
    }
    if (buscarDlg.exec() == QDialog::Accepted && !buscarDlg.resultado.trimmed().isEmpty()) {
        ui->lineEdit_cod_cliente->setText(buscarDlg.resultado.trimmed());
        emit on_lineEdit_cod_cliente_editingFinished();
    } else {
        ui->lineEdit_cod->setFocus();
    }
}

void Tpv::on_btn_buscar_cliente_avanzado_clicked()
{
    abrirBusquedaAvanzadaClientes();
}

void Tpv::on_lineEdit_nobre_cliente_returnPressed()
{
    const QString texto = ui->lineEdit_nobre_cliente->text().trimmed();
    const QString nombreActual = base.nombreCliente(ui->lineEdit_cod_cliente->text()).trimmed();
    // Si coincide con el cliente ya asignado, abrir la lista completa sin restringir
    const QString filtro = (texto.compare(nombreActual, Qt::CaseInsensitive) == 0)
                               ? QString()
                               : texto;
    abrirBusquedaAvanzadaClientes(filtro);
}

void Tpv::on_lineEdit_precio_returnPressed() {}

void Tpv::on_tableView_doubleClicked(const QModelIndex &index)
{
    if (!index.isValid()) {
        return;
    }
    QModelIndex indice = modeloTicket->index(index.row(), 0);
    int idModeloTicket = indice.row();
    const int idLineaTmp = modeloTicket->record(idModeloTicket).value(0).toInt();
    // Ignorar doble clic en líneas automáticas de descuento o regalo
    if (MotorPromociones::esLineaAutoPromo(conf->getConexionLocal(), idLineaTmp)) {
        return;
    }
    ui->lineEdit_cod->setText(modeloTicket->data(modeloTicket->index(idModeloTicket, 2)).toString());
    ui->lineEdit_desc->setText(
        modeloTicket->data(modeloTicket->index(idModeloTicket, 3)).toString());
    ui->lineEdit_Uds->setText(modeloTicket->data(modeloTicket->index(idModeloTicket, 4)).toString());
    ui->lineEdit_precio->setText(
        modeloTicket->data(modeloTicket->index(idModeloTicket, 6)).toString());
    ui->lineEdit_descuento->setText(
        modeloTicket->data(modeloTicket->index(idModeloTicket, 7)).toString());
    ui->lineEdit_6->setText(modeloTicket->data(modeloTicket->index(idModeloTicket, 8)).toString());
    modeloTicket->removeRow(idModeloTicket);
    MotorPromociones::eliminarRegistroLinea(conf->getConexionLocal(), idLineaTmp);
    actualizarParrillaVentas();
    aplicarPromocionesTicketActual();
}

void Tpv::on_tableView_clicked(const QModelIndex &index)
{
    QModelIndex indice = modeloTicket->index(index.row(), 0);
    int idModeloTicket = indice.row();
    datosProducto(modeloTicket->data(modeloTicket->index(idModeloTicket, 2)).toString());
}

void Tpv::on_btn_preTicket_clicked()
{
    QMessageBox msgBox(this);
    msgBox.setWindowTitle("Pre-ticket / Presupuesto");
    msgBox.setText("¿Qué desea imprimir?");
    QPushButton *btnTicket = msgBox.addButton("Ticket", QMessageBox::ActionRole);
    QPushButton *btnPresupuesto = msgBox.addButton("Presupuesto", QMessageBox::ActionRole);
    msgBox.addButton("Cancelar", QMessageBox::RejectRole);
    
    msgBox.exec();
    
    if (msgBox.clickedButton() == btnTicket) {
        QStringList lineaTicket;

        QStringList confTicket = base.recuperarConfigTicket(conf->getConexionLocal());
        if (confTicket.size() < 6) {
            QMessageBox::warning(this, "Impresora",
                                 "La configuración de ticket está incompleta. Revise Configuración → Ticket.");
            return;
        }

        QFile impresora("ticket.txt");
        if (!impresora.open(QIODevice::WriteOnly)) {
            QMessageBox::warning(this, tr("Impresora"),
                                 tr("No se pudo abrir ticket.txt para escritura: %1")
                                     .arg(impresora.errorString()));
            return;
        }
        QTextStream texto(&impresora);
        QString abrirCajon = confTicket.value(4);
        QStringList comandoAbrirCajon = abrirCajon.split(",", Qt::SkipEmptyParts);
        for (int i = 0; i < comandoAbrirCajon.size(); ++i) {
            texto << char(comandoAbrirCajon.at(i).toInt());
        }
        texto << confTicket.value(0) + "\n\n";
        texto << QDate::currentDate().toString("yyyy-MM-dd") + "  "
                     + QTime::currentTime().toString("hh:mm") + "   " + "Ticket: TICKET";
        texto << "\n";
        texto << "UDS|  Producto            |Prec.|Dto|Total\n";
        texto << "------------------------------------------\n";

        for (int i = 0; i < modeloTicket->rowCount(); i++) {
            lineaTicket.clear();
            lineaTicket.append("TICKET");
            for (int x = 2; x < modeloTicket->columnCount(); ++x) {
                lineaTicket.append(modeloTicket->record(i).value(x).toString());
            }
            QString dato;
            dato = lineaTicket.at(3);
            dato = formatearCadena(dato, 3);
            qDebug() << dato;
            texto << dato;
            texto << " ";
            dato = lineaTicket.at(2);
            dato = formatearCadena(dato, 23);
            qDebug() << dato;
            texto << dato;
            texto << " ";
            dato = lineaTicket.at(5);
            dato = formatearCadena(dato, 6);
            texto << dato;
            texto << " ";
            dato.clear();
            dato = lineaTicket.at(6);
            dato = formatearCadena(dato, 2);
            texto << dato;
            texto << " ";
            dato.clear();
            dato = lineaTicket.at(7);
            dato = formatearCadena(dato, 6);
            texto << dato;
            texto << "\n";
            dato.clear();
            qDebug() << lineaTicket;
        }
        texto << "\n\n";
        texto << "Total : " + QString::number(calcularPrecioTotal()) + "\n";

        texto << "\n\n\n";
        texto << confTicket.value(1);
        texto << "\n\n\n\n";
        QString codCorte = confTicket.value(5);
        QStringList cadaCodCorte = codCorte.split(",", Qt::SkipEmptyParts);
        for (int i = 0; i < cadaCodCorte.size(); ++i) {
            texto << char(cadaCodCorte.at(i).toInt());
        }
        texto << "\n\n";
        impresora.close();

        // SEC: imprimir copiando los bytes del ticket al dispositivo de impresión
        // sin pasar por un shell (evita inyección de comandos vía la ruta configurada).
        QFile ficheroTicket("ticket.txt");
        if (!ficheroTicket.open(QIODevice::ReadOnly)) {
            qWarning() << "Tpv::imprimirPreticket: no se pudo abrir ticket.txt:"
                       << ficheroTicket.errorString();
        } else {
            QFile impresoraDevice(confTicket.value(3));
            if (!impresoraDevice.open(QIODevice::WriteOnly | QIODevice::Append)) {
                qWarning() << "Tpv::imprimirPreticket: no se pudo abrir la impresora"
                           << confTicket.value(3) << ":" << impresoraDevice.errorString();
            } else {
                impresoraDevice.write(ficheroTicket.readAll());
                impresoraDevice.close();
            }
            ficheroTicket.close();
        }
    } else if (msgBox.clickedButton() == btnPresupuesto) {
        QTextDocument documento;
        QString html = R"(
<html>
<head>
  <meta charset='utf-8'>
  <style>
    body {
      font-family: Arial, Helvetica, sans-serif;
      font-size: 9.5pt;
      color: #2b2d42;
      margin: 0;
      padding: 0;
    }
    table.header-bar {
      width: 100%;
      border-bottom: 2.5px solid #588157;
      padding-bottom: 8px;
      margin-bottom: 12px;
    }
    .store-title {
      font-size: 16.5pt;
      font-weight: bold;
      color: #344e41;
      letter-spacing: 0.8px;
    }
    .store-sub {
      font-size: 8.5pt;
      color: #588157;
      font-weight: bold;
      text-transform: uppercase;
      letter-spacing: 0.6px;
      margin-top: 2px;
    }
    .store-contact {
      font-size: 8.5pt;
      color: #4f5d47;
      margin-top: 4px;
      line-height: 1.35;
    }
    .doc-card {
      border: 1.5px solid #a3b18a;
      background-color: #f6f8f5;
      border-radius: 5px;
      padding: 9px 12px;
      text-align: right;
    }
    .doc-type {
      font-size: 13.5pt;
      font-weight: bold;
      color: #344e41;
      letter-spacing: 0.8px;
    }
    .doc-num {
      font-size: 10.5pt;
      font-weight: bold;
      color: #588157;
      margin: 2px 0;
    }
    .doc-detail {
      font-size: 8pt;
      color: #495057;
      line-height: 1.35;
    }
    table.middle-block {
      width: 100%;
      margin-bottom: 14px;
    }
    .box-emisor {
      border-left: 3.5px solid #588157;
      background-color: #fafbfa;
      border-top: 1px solid #e3eade;
      border-right: 1px solid #e3eade;
      border-bottom: 1px solid #e3eade;
      border-radius: 0 4px 4px 0;
      padding: 9px 11px;
      font-size: 8.5pt;
      line-height: 1.4;
    }
    .box-cliente {
      border-right: 3.5px solid #588157;
      background-color: #fafbfa;
      border-top: 1px solid #e3eade;
      border-left: 1px solid #e3eade;
      border-bottom: 1px solid #e3eade;
      border-radius: 4px 0 0 4px;
      padding: 9px 11px;
      font-size: 8.5pt;
      line-height: 1.4;
      text-align: right;
    }
    .box-tag {
      font-size: 7.5pt;
      font-weight: bold;
      text-transform: uppercase;
      color: #588157;
      letter-spacing: 0.5px;
      margin-bottom: 4px;
    }
    table.lineas {
      width: 100%;
      border-collapse: collapse;
      margin-top: 6px;
      margin-bottom: 12px;
    }
    table.lineas th {
      background-color: #344e41;
      color: #ffffff;
      padding: 7px 8px;
      font-size: 8.5pt;
      font-weight: bold;
      text-align: right;
    }
    table.lineas th.col-desc { text-align: left; }
    table.lineas td {
      padding: 6px 8px;
      border-bottom: 1px solid #dde5d9;
      font-size: 8.5pt;
      text-align: right;
    }
    table.lineas td.col-desc { text-align: left; }
    table.lineas tr:nth-child(even) td { background-color: #f7f9f6; }
    table.tax-mini-table {
      width: 100%;
      border-collapse: collapse;
      font-size: 8pt;
    }
    table.tax-mini-table th {
      background-color: #f6f8f5;
      color: #344e41;
      padding: 5px 6px;
      border-bottom: 1.5px solid #a3b18a;
      text-align: right;
      font-weight: bold;
    }
    table.tax-mini-table td {
      padding: 5px 6px;
      border-bottom: 1px solid #e1e8dc;
      text-align: right;
    }
  </style>
</head>
<body>

  <!-- CABECERA DE LA TIENDA -->
  <table class="header-bar" cellpadding="0" cellspacing="0">
    <tr>
      <td style="width: 58%; vertical-align: top;">
        <div class="store-title">%NOMBRE_TIENDA%</div>
        <div class="store-sub">Dietética &bull; Alimentación Ecológica &bull; Salud Natural</div>
        <div class="store-contact">
          %DIRECCION_TIENDA% &bull; %CIUDAD_TIENDA%<br>
          %CONTACTO_TIENDA%
        </div>
      </td>
      <td style="width: 42%; vertical-align: top;">
        <div class="doc-card">
          <div class="doc-type">PRESUPUESTO</div>
          <div class="doc-num">VALORADO</div>
          <div class="doc-detail">
            Fecha: <b>%FECHA%</b><br>
            Validez: <b>15 días naturales</b>
          </div>
        </div>
      </td>
    </tr>
  </table>

  <!-- SECCIÓN CENTRAL: EMISOR - LOGO HERBOLARIO CENTRAL MÁS GRANDE - CLIENTE -->
  <table class="middle-block" cellpadding="0" cellspacing="4">
    <tr>
      <td style="width: 37%; vertical-align: middle;">
        <div class="box-emisor">
          <div class="box-tag">Emisor del Presupuesto</div>
          <b>%NOMBRE_TIENDA%</b><br>
          %DIRECCION_TIENDA%<br>
          %CIUDAD_TIENDA%
        </div>
      </td>
      <td style="width: 26%; vertical-align: middle; text-align: center;">
        <img src="%LOGO_SRC%" height="100" style="max-height: 105px; max-width: 140px;" alt="Logo Herbolario" />
      </td>
      <td style="width: 37%; vertical-align: middle;">
        <div class="box-cliente">
          <div class="box-tag">Destinatario / Cliente</div>
          <b>%CLIENTE%</b>
        </div>
      </td>
    </tr>
  </table>

  <!-- TABLA DE ARTÍCULOS -->
  <table class="lineas" cellpadding="0" cellspacing="0">
    <thead>
      <tr>
        <th style="width: 8%; text-align: center;">UDS</th>
        <th class="col-desc" style="width: 46%;">DESCRIPCIÓN DEL ARTÍCULO</th>
        <th style="width: 13%;">PRECIO</th>
        <th style="width: 9%;">DTO.</th>
        <th style="width: 10%;">IVA</th>
        <th style="width: 14%;">TOTAL</th>
      </tr>
    </thead>
    <tbody>
      %LINEAS%
    </tbody>
  </table>

  <!-- DESGLOSE FISCAL Y TOTAL BIEN DESTACADO Y VISIBLE (MODELO 3) -->
  <table style="width: 100%; margin-top: 6px;" cellpadding="0" cellspacing="6">
    <tr>
      <td style="width: 55%; vertical-align: top;">
        <div style="font-size: 8pt; font-weight: bold; color: #344e41; text-transform: uppercase; margin-bottom: 4px;">
          Desglose Estimado de Impuestos
        </div>
        <table class="tax-mini-table">
          <thead>
            <tr>
              <th style="text-align: center;">TIPO</th>
              <th>BASE IMP.</th>
              <th>CUOTA IVA</th>
              <th>TOTAL</th>
            </tr>
          </thead>
          <tbody>
            %TABLA_DESGLOSE_IVA%
          </tbody>
        </table>
      </td>
      <td style="width: 45%; vertical-align: top;">
        <table style="width: 100%; font-size: 8.5pt; margin-bottom: 6px;">
          <tr>
            <td style="text-align: right; color: #555;">Base Imponible Neta:</td>
            <td style="text-align: right; width: 85px; font-weight: bold;">%BASE% €</td>
          </tr>
          <tr>
            <td style="text-align: right; color: #555;">Total Impuestos (IVA):</td>
            <td style="text-align: right; font-weight: bold;">%IVA% €</td>
          </tr>
        </table>
        
        <!-- CUADRO DE TOTAL: MARCO SOBRE FONDO SALVIA SUAVE (MODELO 3) -->
        <table style="width: 100%; border: 2.5px solid #344e41; border-collapse: collapse;" cellpadding="0" cellspacing="0">
          <tr>
            <td bgcolor="#eef4ed" style="background-color: #eef4ed; padding: 10px 14px; text-align: right;">
              <div style="font-size: 8.5pt; font-weight: bold; text-transform: uppercase; letter-spacing: 0.8px; color: #588157;">
                TOTAL PRESUPUESTO
              </div>
              <div style="font-size: 18pt; font-weight: bold; color: #344e41; margin-top: 2px;">
                %TOTAL% €
              </div>
            </td>
          </tr>
        </table>
      </td>
    </tr>
  </table>

  <!-- PIE INFORMATIVO -->
  <table style="width: 100%; margin-top: 14px; border-top: 1px solid #cbd5c5; padding-top: 8px; font-size: 7.5pt; color: #71806a;" cellpadding="0" cellspacing="0">
    <tr>
      <td style="vertical-align: middle; line-height: 1.35; text-align: center;">
        <i>Presupuesto de carácter informativo no vinculante sujeto a disponibilidad de stock.</i><br>
        <span style="color: #588157; font-weight: bold;">%NOMBRE_TIENDA% &bull; Cuidando tu salud de forma natural.</span>
      </td>
    </tr>
  </table>

</body>
</html>
)";

        QStringList datosTienda = base.datosTiendaLocal(conf->getConexionLocal());
        QString nombreTienda = datosTienda.size() > 1 ? datosTienda.at(1).trimmed() : "";
        QString direccionTienda = datosTienda.size() > 2 ? datosTienda.at(2).trimmed() : "";
        QString ciudadTienda = datosTienda.size() > 3 ? datosTienda.at(3).trimmed() : "";
        QString telefonoTienda = datosTienda.size() > 4 ? datosTienda.at(4).trimmed() : "";
        QString whatsappTienda = datosTienda.size() > 5 ? datosTienda.at(5).trimmed() : "";
        QString emailTienda = datosTienda.size() > 6 ? datosTienda.at(6).trimmed() : "";

        if (nombreTienda.isEmpty()) {
            nombreTienda = base.nombreConexionLocal();
            if (nombreTienda.isEmpty() || nombreTienda == "DB") {
                nombreTienda = "Herbolario";
            }
        }
        QString nombreTiendaDisplay = nombreTienda.toUpper();
        if (!nombreTiendaDisplay.contains("HERBOLARIO") && !nombreTiendaDisplay.contains("EMEICJAC")) {
            nombreTiendaDisplay = "HERBOLARIO " + nombreTiendaDisplay;
        }

        QString contactoTienda = "";
        if (!telefonoTienda.isEmpty()) {
            contactoTienda += "Tel: <b>" + telefonoTienda + "</b>";
        }
        if (!whatsappTienda.isEmpty()) {
            if (!contactoTienda.isEmpty()) contactoTienda += " &bull; ";
            contactoTienda += "WhatsApp: <b>" + whatsappTienda + "</b>";
        }
        if (!emailTienda.isEmpty()) {
            if (!contactoTienda.isEmpty()) contactoTienda += " &bull; ";
            contactoTienda += emailTienda;
        }

        // Resolver logotipo configurado en Directorios ("Logo factura" -> logofactura)
        QString logoFacturaConfig = base.devolverDirectorio("logofactura");
        QString logoSrc = "";
        if (!logoFacturaConfig.isEmpty() && QFile::exists(logoFacturaConfig)) {
            logoSrc = logoFacturaConfig;
        } else {
            QString logoGeneral = base.devolverDirectorio("logo");
            if (!logoGeneral.isEmpty() && QFile::exists(logoGeneral)) {
                logoSrc = logoGeneral;
            } else if (QFile::exists(base.devolverDirectorio("imagenes") + "/Solo_Logo.png")) {
                logoSrc = base.devolverDirectorio("imagenes") + "/Solo_Logo.png";
            } else if (QFile::exists(QCoreApplication::applicationDirPath() + "/Solo_Logo.png")) {
                logoSrc = QCoreApplication::applicationDirPath() + "/Solo_Logo.png";
            } else {
                logoSrc = ":/imagenes/Solo_Logo.png";
            }
        }

        html.replace("%NOMBRE_TIENDA%", nombreTiendaDisplay);
        html.replace("%DIRECCION_TIENDA%", direccionTienda);
        html.replace("%CIUDAD_TIENDA%", ciudadTienda);
        html.replace("%CONTACTO_TIENDA%", contactoTienda);
        html.replace("%LOGO_SRC%", logoSrc);
        QString clienteTexto = ui->lineEdit_nobre_cliente->text().trimmed();
        html.replace("%CLIENTE%", clienteTexto.isEmpty() ? "Cliente de Mostrador" : clienteTexto);
        html.replace("%FECHA%", QDate::currentDate().toString("yyyy-MM-dd"));
        
        double totalBase = 0;
        double totalIva = 0;
        QString lineasHTML;
        QMap<int, QPair<double, double>> desgloseIva;
        
        for (int i = 0; i < modeloTicket->rowCount(); i++) {
            QString descripcion = modeloTicket->record(i).value(3).toString();
            QString cantidad = modeloTicket->record(i).value(4).toString();
            double tipoIvaVal = modeloTicket->record(i).value(5).toDouble();
            double precioVal = modeloTicket->record(i).value(6).toDouble();
            double dtoVal = modeloTicket->record(i).value(7).toDouble();
            double totalLinea = modeloTicket->record(i).value(8).toDouble();

            int tipoIvaInt = qRound(tipoIvaVal);
            double baseTMP = totalLinea / (1.0 + (tipoIvaVal / 100.0));
            double ivaTMP = totalLinea - baseTMP;

            totalBase += baseTMP;
            totalIva += ivaTMP;

            desgloseIva[tipoIvaInt].first += baseTMP;
            desgloseIva[tipoIvaInt].second += ivaTMP;

            QString dtoString = (dtoVal > 0.0) ? QString::number(dtoVal, 'f', 2) + " %" : "-";

            lineasHTML += QString(R"(
            <tr>
                <td style="text-align: center;">%1</td>
                <td class="col-desc">%2</td>
                <td>%3 €</td>
                <td>%4</td>
                <td>%5 %</td>
                <td>%6 €</td>
            </tr>
        )").arg(cantidad,
                descripcion,
                QString::number(precioVal, 'f', 2),
                dtoString,
                QString::number(tipoIvaVal, 'f', 0),
                QString::number(totalLinea, 'f', 2));
        }
        
        html.replace("%LINEAS%", lineasHTML);

        QString desgloseHTML;
        for (auto it = desgloseIva.begin(); it != desgloseIva.end(); ++it) {
            int tipo = it.key();
            double baseSub = it.value().first;
            double cuotaSub = it.value().second;
            double totalSub = baseSub + cuotaSub;

            desgloseHTML += QString(R"(
            <tr>
                <td style="text-align: center;">%1 %</td>
                <td>%2 €</td>
                <td>%3 €</td>
                <td>%4 €</td>
            </tr>
        )").arg(QString::number(tipo),
                QString::number(baseSub, 'f', 2),
                QString::number(cuotaSub, 'f', 2),
                QString::number(totalSub, 'f', 2));
        }
        if (desgloseHTML.isEmpty()) {
            desgloseHTML = "<tr><td colspan='4' style='text-align: center;'>Sin impuestos desglosados</td></tr>";
        }
        html.replace("%TABLA_DESGLOSE_IVA%", desgloseHTML);

        html.replace("%BASE%", QString::number(totalBase, 'f', 2));
        html.replace("%IVA%", QString::number(totalIva, 'f', 2));
        html.replace("%TOTAL%", QString::number(totalBase + totalIva, 'f', 2));
        
        documento.setHtml(html);
        QPrinter printer(QPrinter::HighResolution);
        printer.setOutputFormat(QPrinter::PdfFormat);
        printer.setOutputFileName(base.devolverDirectorio("documentos") + "/Presupuesto.pdf");
        printer.setPageSize(QPageSize::A4);
        printer.setPageMargins(QMargins(15, 15, 15, 15), QPageLayout::Millimeter);
        documento.print(&printer);
        QProcess::startDetached("xdg-open", QStringList() << base.devolverDirectorio("documentos") + "/Presupuesto.pdf");
    }
}

#include "encargosdialog.h"

void Tpv::on_btn_encargo_clicked()
{
    QString codCliente = ui->lineEdit_cod_cliente->text();
    QString nombreCliente = ui->lineEdit_nobre_cliente->text();
    QString codArticulo = ui->lineEdit_cod->text();
    QString descArticulo = ui->lineEdit_desc->text();
    QString usuarioSistema = conf->getUsuario();
    if (usuarioSistema.isEmpty()) usuarioSistema = ui->comboBox_vendedor->currentText();

    EncargosDialog dialog(codCliente, nombreCliente, codArticulo, descArticulo, usuarioSistema, this);

    // Si la parrilla del TPV contiene líneas abiertas, cargarlas como productos iniciales en el diálogo
    if (modeloTicket && modeloTicket->rowCount() > 0) {
        QList<LineaEncargo> lineasTpv;
        for (int r = 0; r < modeloTicket->rowCount(); ++r) {
            QString c = modeloTicket->data(modeloTicket->index(r, 2)).toString();
            QString d = modeloTicket->data(modeloTicket->index(r, 3)).toString();
            int cant = modeloTicket->data(modeloTicket->index(r, 4)).toInt();
            double p = modeloTicket->data(modeloTicket->index(r, 6)).toDouble();
            if (!c.isEmpty() && c != "0") {
                LineaEncargo l;
                l.codArticulo = c;
                l.descripcion = d;
                l.cantidad = (cant > 0) ? cant : 1;
                l.pvp = p;
                lineasTpv.append(l);
            }
        }
        if (!lineasTpv.isEmpty()) {
            dialog.setLineas(lineasTpv);
        }
    }

    if (dialog.exec() == QDialog::Accepted) {
        QList<LineaEncargo> lineasDialog = dialog.getLineas();
        if (lineasDialog.isEmpty() && dialog.getCodArticulo().isEmpty()) {
            QMessageBox::warning(this, "Aviso", "No se puede crear el encargo, debe añadir al menos un producto.");
            return;
        }

        QString finalCodArticulo = dialog.getCodArticulo();
        QString finalCodCliente = dialog.getCodCliente();
        int cantidad = dialog.getCantidad();
        double anticipo = dialog.getAnticipo();
        QString formaPago = dialog.getFormaPago();
        QString notas = dialog.getNotas();

        if (finalCodCliente.isEmpty()) {
            QMessageBox::warning(this, "Aviso", "No se puede crear el encargo, falta seleccionar el cliente.");
            return;
        }

        // Insertar en la cabecera de encargos
        QSqlQuery query(QSqlDatabase::database(conf->getConexionLocal()));
        query.prepare("INSERT INTO encargos (id_cliente, cod_articulo, cantidad, notas, empleado, anticipo, forma_pago, estado) "
                      "VALUES (?, ?, ?, ?, ?, ?, ?, 'Pendiente')");
        query.bindValue(0, finalCodCliente.toInt());
        query.bindValue(1, finalCodArticulo);
        query.bindValue(2, cantidad);
        query.bindValue(3, notas);
        query.bindValue(4, usuarioSistema);
        query.bindValue(5, anticipo);
        query.bindValue(6, formaPago);
        
        if (!query.exec()) {
            QMessageBox::critical(this, "Error", "No se pudo guardar el encargo:\n" + query.lastError().text());
            return;
        }
        int idNuevoEncargo = query.lastInsertId().toInt();

        // Insertar las líneas de productos en encargos_lineas
        QSqlQuery qLin(QSqlDatabase::database(conf->getConexionLocal()));
        qLin.prepare("INSERT INTO encargos_lineas (id_encargo, cod_articulo, descripcion, cantidad, pvp) VALUES (?, ?, ?, ?, ?)");
        for (const LineaEncargo &l : lineasDialog) {
            qLin.bindValue(0, idNuevoEncargo);
            qLin.bindValue(1, l.codArticulo);
            qLin.bindValue(2, l.descripcion);
            qLin.bindValue(3, l.cantidad);
            qLin.bindValue(4, l.pvp);
            qLin.exec();
        }

        baseDatos base;
        base.crearNota(conf->getConexionLocal(),
                       QString("Encargo #%1: %2").arg(QString::number(idNuevoEncargo), dialog.getDescArticulo()),
                       QString("Encargo #%1\nCliente ID: %2\nProductos: %3\nForma Pago Anticipo: %4\nNotas: %5").arg(QString::number(idNuevoEncargo), finalCodCliente, QString::number(lineasDialog.size()), formaPago, notas),
                       usuarioSistema,
                       "",
                       "Alta");

        // Si el usuario indicó que se imprima comprobante por la impresora de tickets
        if (dialog.getImprimirTicket()) {
            ImprimirTicket::imprimirComprobanteEncargo(idNuevoEncargo,
                                                      finalCodCliente,
                                                      finalCodArticulo,
                                                      dialog.getDescArticulo(),
                                                      cantidad,
                                                      anticipo,
                                                      formaPago,
                                                      notas,
                                                      usuarioSistema);
        }
        
        // Si hay un anticipo, registrarlo en los movimientos de caja en efectivo solo si la forma de pago es en EFECTIVO.
        // Si es con Tarjeta u otro medio no-efectivo, se incluirá automáticamente en las Ventas por Tarjeta de Cajas.
        if (anticipo > 0) {
            baseDatos base;
            bool esEfectivo = base.esFormaPagoEfectivo(formaPago, conf->getConexionLocal());
            
            if (esEfectivo) {
                QStringList datosES;
                datosES.append(QDate::currentDate().toString("yyyy-MM-dd"));
                datosES.append(QTime::currentTime().toString("hh:mm:ss"));
                datosES.append(QString::number(anticipo, 'f', 2));
                datosES.append("1"); // ID motivo ingreso en caja
                datosES.append(QString("Anticipo Encargo (Efectivo) [Cliente %1] - %2")
                                   .arg(finalCodCliente, finalCodArticulo));
                
                if (!base.insertarES(datosES, conf->getConexionLocal(), conf->getUsuario())) {
                    QMessageBox::warning(this, "Aviso", "El encargo se guardó, pero no se pudo registrar el anticipo en el cajón de efectivo.");
                } else {
                    QMessageBox::information(this, "Éxito", "Encargo creado y anticipo registrado en el cajón de efectivo correctamente.");
                }
            } else {
                QMessageBox::information(this, "Éxito", QString("Encargo creado y anticipo de %1 € (%2) registrado correctamente.").arg(QString::number(anticipo, 'f', 2), formaPago));
            }
        } else {
            QMessageBox::information(this, "Éxito", "Encargo creado correctamente (sin anticipo).");
        }
        
        ui->lineEdit_cod->clear();
        ui->lineEdit_desc->clear();
        ui->lineEdit_cod->setFocus();
    }
}

/**
 * @brief Marca el vale como usado en la BD local y propaga el cambio a la nube.
 *
 * Graba la l\u00ednea de descuento en el ticket, marca el vale como USADO (estado=2)
 * en la BD local y, si hay conexi\u00f3n, tambi\u00e9n en la nube. El SyncManager se
 * encarga de bajar el cambio al resto de tiendas en su pr\u00f3ximo ciclo (5 min).
 * Si la nube no est\u00e1 disponible, el trigger local de sync_cola garantiza que
 * el cambio se subir\u00e1 autom\u00e1ticamente cuando se recupere la conexi\u00f3n.
 *
 * @param ticket   N\u00famero de ticket al que se a\u00f1ade la l\u00ednea de vale
 * @param idVale   ID del vale a marcar como usado
 * @param cantVale Importe del vale (se descuenta en el ticket)
 */
void Tpv::usarVale(const QString &serie, int idVale, double cantVale)
{
    // --- 1. Grabar línea negativa de descuento en el ticket ---
    QStringList lineaTicket;
    lineaTicket.append(serie);
    lineaTicket.append("9999999999999");          // código reservado para vales
    lineaTicket.append("Vale fidelidad");
    lineaTicket.append("1");                       // cantidad
    lineaTicket.append("0");                       // IVA
    lineaTicket.append(QString::number(cantVale)); // precio
    lineaTicket.append("0");                       // descuento
    lineaTicket.append("-" + QString::number(cantVale)); // total negativo
    lineaTicket.append(QDate::currentDate().toString("yyyy-MM-dd"));
    lineaTicket.append(QTime::currentTime().toString("hh:mm"));
    if (!base.grabarLineaTicket(lineaTicket)) {
        throw std::runtime_error("Error al grabar la línea del vale en el ticket");
    }

    QString conexionLocal = conf->getConexionLocal();

    // --- 2. Marcar vale como USADO en la BD local (la nube se actualiza tras db.commit()) ---
    if (!base.usarVale(conexionLocal, idVale)) {
        throw std::runtime_error("Error al marcar el vale como usado en la BD local");
    }
    qDebug() << "Vale" << idVale << "marcado como usado en BD local";
}

// listaConexionesRemotas = conf->getNombreConexiones();
// qDebug() << listaConexionesRemotas;
// conexionLocal = conf->getConexionLocal();
// qDebug() << conexionLocal;
// if (base.usarVale(conexionLocal, idVale)) {
//     qDebug() << "Vale usado";
// } else {
//     qDebug() << "Error al usar el vale";
// }
// for (int i = 0; i < listaConexionesRemotas.length(); i++) {
//     if (!base.usarVale(listaConexionesRemotas.at(i), idVale)) {
//         qDebug() << "Error al marcar vale en tienda " << listaConexionesRemotas.at(i);
//         base.valesPendientesMarcar(conexionLocal, listaConexionesRemotas.at(i), idVale);
//     } else {
//         qDebug() << "Vale marcado en tienda " << listaConexionesRemotas.at(i);
//     }
// }
//}
//ClickableLabel::ClickableLabel(QWidget *parent, Qt::WindowFlags f) : QLabel(parent)
//{

//}

//ClickableLabel::~ClickableLabel()
//{

//}

//void ClickableLabel::mousePressEvent(QMouseEvent *event)
//{
//    emit clicked();
//}
void Tpv::on_btnGestorEncargos_clicked()
{
    GestorEncargosDialog dial("", this);
    dial.exec();
}

